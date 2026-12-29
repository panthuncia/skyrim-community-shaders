#include "ExponentialHeightFogPasses.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"

#include <winrt/base.h>

#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameClock.h"

#include "Deferred.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/IBL.h"
#include "Features/IBL/IBLPasses.h"
#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/LightCulling.h"
#include "Features/LightLimitFix/LocalShadowsPasses.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/PhysicalSkyPasses.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/Skylighting.h"
#include "Features/Skylighting/SkylightingPasses.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"
#include "Features/ViewAtmosphere.h"
#include "Features/ViewAtmosphere/ViewAtmospherePasses.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/DepthViewSource.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"

#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/VersionedTexture.h>

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace
{
	constexpr const char* kClientId = "cs.exp-height-fog";
	constexpr const char* kShaderDir = "ExponentialHeightFog/";
	// After IBL and Skylighting at the Prepass anchor. The graph orders the reads of their outputs anyway.
	constexpr std::int32_t kOrder = 300;

	using RenderGraph::AnchorPasses::Bind;

	// The frame's LATCH entries, plus the directional shadow light the upload pass copies into its buffer (t98).
	struct LatchData
	{
		ExponentialHeightFog::VolumetricFogCB fog;
		ExponentialHeightFog::EngineLocalShadows engineShadows;
		Deferred::DirectionalShadowLightData directionalShadow;
	};
	static_assert(offsetof(LatchData, engineShadows) % 16 == 0 && offsetof(LatchData, directionalShadow) % 16 == 0);

	/** @brief A resource the client holds or imported, or one another client publishes by name. */
	struct Source
	{
		FrameAnchors::Texture resource;
		std::string name;
		// For a shader that reads a Texture2DArray.
		bool wholeArray = false;

		explicit operator bool() const { return resource || !name.empty(); }
		bool operator==(const Source&) const = default;

		/** @brief Handle 0 for an input the client does not have. */
		Bind Bound() const
		{
			if (resource)
				return wholeArray ? Bind::SrvArray(resource) : Bind::Srv(resource);
			if (name.empty())
				return Bind::Unused();
			return Bind::Published(name, wholeArray ? static_cast<std::uint32_t>(org::SRVViewType::Texture2DArrayFull) : UINT32_MAX);
		}
	};

	Source NamedSource(std::string_view a_id, bool a_wholeArray = false) { return { nullptr, std::string(a_id), a_wholeArray }; }

	enum Input : std::uint32_t
	{
		kDepth,
		kDirectionalShadowMap,
		kEnvIBL,
		kSkyIBL,
		kProbes,
		kShadowHeights,
		kCloudShadows,
		kPhysSkyTransmittance,
		kPhysSkyShadowVolume,
		kPhysSkyShadowMean,
		kLights,
		kLightList,
		kLightGrid,
		kLocalShadows,
		kLocalShadowMaps,
		kEngineShadowMaps,
		kInputs
	};

	/** @brief What the client reads and whether it keeps history, as the last Prepass found them. Not frame variables. */
	struct FogSeen
	{
		bool farEnabled = false;
		bool temporal = false;
		std::array<Source, kInputs> inputs;

		bool operator==(const FogSeen&) const = default;
	};

	/** @brief The client's key. A change registers a new client. The volumes' extents are not in it: they are versions. */
	struct Shape
	{
		bool nearGroupReduce = false;
		bool farGroupReduce = false;
		FogSeen observed;

		bool operator==(const Shape&) const = default;
	};

	struct Programs
	{
		RenderGraph::Programs::Fixed<ComputeProgram> depth, depthGroupReduce, material, scattering, integration;
	};

	/** @brief Made once at Setup and shared by every shape. */
	struct Fixed
	{
		std::array<Programs, 2> programs;  // the near volume's, then the far volume's
		org::OwnedDescriptorBinding linearSampler, shadowSampler;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
	};

	enum class Step : std::uint8_t
	{
		Depth,
		Material,
		Scattering,
		Integration,
		Count
	};

	/** @brief The near volume's four steps, then the far volume's. */
	constexpr std::uint32_t GateEntry(bool a_far, Step a_step)
	{
		return (a_far ? static_cast<std::uint32_t>(Step::Count) : 0u) + static_cast<std::uint32_t>(a_step);
	}

	/** @brief Each is one texel while the volumes are off. None is aliased: a version's backing is placed when it is made. */
	struct VolumeTextures
	{
		RenderGraph::Frame::DeclaredTexture3D vBuffer, scattering, scatteringHistory, integrated;
		RenderGraph::Frame::DeclaredTexture2D conservativeDepth, conservativeDepthHistory;

		void Register(org::RenderGraph& a_graph) const
		{
			const auto all = [&](const auto&... a_textures) { (a_textures->Register(a_graph), ...); };
			all(vBuffer, scattering, scatteringHistory, integrated, conservativeDepth, conservativeDepthHistory);
		}

		/** @brief The adopted versions' extent, which all six share. */
		DirectX::XMUINT4 Size() const
		{
			const auto extent = RenderGraph::Frame::Revision::Adopted().Extent(integrated);
			return { extent[0], extent[1], extent[2], 0 };
		}

		/** @brief Whether a submitted run copied into the bound histories. */
		bool HistoryWritten() const
		{
			const auto& adopted = RenderGraph::Frame::Revision::Adopted();
			return adopted.Written(scatteringHistory) && adopted.Written(conservativeDepthHistory);
		}
	};

	/** @brief The versions a commit read, for its run's executed callback to mark written. Null: the run does not write it. */
	struct FogWrites
	{
		const void* integrated = nullptr;
		const void* scatteringHistory = nullptr;
		const void* depthHistory = nullptr;
	};

	std::array<std::uint32_t, 3> FogGroups(const DirectX::XMUINT4& a_size, Step a_step, bool a_groupReduce)
	{
		const std::uint32_t groupsX = (a_size.x + 7) / 8;
		const std::uint32_t groupsY = (a_size.y + 7) / 8;
		if (a_step == Step::Depth && a_groupReduce)
			return { a_size.x, a_size.y, 1 };
		return { groupsX, groupsY, a_step == Step::Depth || a_step == Step::Integration ? 1 : (a_size.z + 3) / 4 };
	}

	// Runs without the fog's frame copy too. Their history is never read, since the next graph frame is not consecutive.
	struct HistoryBindings
	{
		org::ResourceBindingToken scattering, scatteringHistory, depth, depthHistory;
	};

	struct HistoryFrame
	{};

	class HistoryPass final : public org::TypedRenderGraphPass<HistoryPass, HistoryFrame, HistoryBindings>
	{
	public:
		/** @brief a_textures stay for the session. */
		HistoryPass(std::shared_ptr<const Shape> a_shape, const VolumeTextures& a_textures) :
			shape(std::move(a_shape)), textures(a_textures) {}

		HistoryBindings Declare(org::PassBuilder& a_builder)
		{
			using RenderGraph::AnchorPasses::TextureOf;
			a_builder.PreferQueue(org::QueueKind::Graphics);
			return { a_builder.CopySource(TextureOf(*textures.scattering)), a_builder.CopyDestination(TextureOf(*textures.scatteringHistory)),
				a_builder.CopySource(TextureOf(*textures.conservativeDepth)), a_builder.CopyDestination(TextureOf(*textures.conservativeDepthHistory)) };
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, shape.get()); }

		HistoryFrame Prepare(const HistoryBindings&, const org::PassPrepareContext&) const { return {}; }

		static void Record(const HistoryBindings& a_bindings, const HistoryFrame&, org::PassRecordContext& a_recording)
		{
			// Zero extents copy the whole mip in both backends.
			auto& commands = a_recording.Commands();
			const auto copy = [&](org::ResourceBindingToken a_from, org::ResourceBindingToken a_to) {
				const rhi::TextureCopyRegion to{ .texture = a_recording.Resolve(a_to).GetHandle(), .depth = 0 };
				const rhi::TextureCopyRegion from{ .texture = a_recording.Resolve(a_from).GetHandle(), .depth = 0 };
				commands.CopyTextureRegion(to, from);
			};
			copy(a_bindings.scattering, a_bindings.scatteringHistory);
			copy(a_bindings.depth, a_bindings.depthHistory);
		}

	private:
		std::shared_ptr<const Shape> shape;
		const VolumeTextures& textures;
	};

	/** @brief By published id while a_view is that id's export, so the read is ordered after the producer. Empty otherwise. */
	Source Published(std::string_view a_id, ID3D11ShaderResourceView* a_view)
	{
		if (PublishedResources::IsExportOf(a_view, a_id))
			return NamedSource(a_id);
		return {};
	}

	Source ShadowMap(ID3D11ShaderResourceView* a_view, const char* a_id)
	{
		return { RenderGraph::DepthViewSource::Of(a_view).Resolve(a_id), {}, true };
	}

	/** @brief As Util::GetCurrentSceneDepthSRV(true). */
	Source SceneDepth(ID3D11ShaderResourceView* a_view)
	{
		auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
		if (!a_view || !renderer)
			return {};
		using RenderGraph::Engine::Tripwire::Unwrap;
		if (Unwrap(a_view) == Unwrap(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV))
			return { FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY)), {} };
		return Published(TerrainBlendingPasses::kBlendedDepth16Id, a_view);
	}

	/** @brief The client's inputs before a Prepass saw any, so a world frame with the volumes on always has a client. */
	FogSeen FirstObservation()
	{
		FogSeen first;
		first.temporal = Util::GetTemporal();
		first.inputs[kDepth] = { FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY)), {} };
		if (!first.inputs[kDepth])
			RenderGraph::Fatal(ExponentialHeightFogPasses::kName, "the engine's depth cannot be imported for the first client");
		return first;
	}

	constexpr UINT kVolumeViews = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

	RenderGraph::Programs::Fixed<ComputeProgram> QueueProgram(const char* a_source, const std::vector<std::string>& a_defines, std::uint32_t a_words)
	{
		std::vector<std::pair<std::string, std::string>> defines;
		for (const auto& name : a_defines)
			defines.emplace_back(name, "");
		return RenderGraph::Programs::Queue("ExponentialHeightFog",
			ComputeProgram::Desc{ .source = std::string(kShaderDir) + a_source, .constantWords = a_words, .defines = RenderGraph::AnchorPasses::Defines(defines) });
	}

	void QueuePrograms(Programs& a_programs, bool a_far)
	{
		std::vector<std::string> volumeDefines;
		if (a_far)
			volumeDefines.emplace_back("VOLUMETRIC_FOG_FAR_GRID");
		auto scatteringDefines = volumeDefines;
		if (globals::features::lightLimitFix.loaded)
			scatteringDefines.emplace_back("LIGHT_LIMIT_FIX");
		if (globals::features::terrainShadows.loaded)
			scatteringDefines.emplace_back("TERRAIN_SHADOWS");
		if (globals::features::cloudShadows.loaded)
			scatteringDefines.emplace_back("CLOUD_SHADOWS");
		if (globals::features::physicalSky.loaded)
			scatteringDefines.emplace_back("PHYSICAL_SKY");
		auto groupDefines = volumeDefines;
		groupDefines.emplace_back("GROUP_REDUCE");

		a_programs.depth = QueueProgram("VolumetricFogConservativeDepthCS.hlsl", volumeDefines, 8);
		a_programs.depthGroupReduce = QueueProgram("VolumetricFogConservativeDepthCS.hlsl", groupDefines, 8);
		a_programs.material = QueueProgram("VolumetricFogMaterialCS.hlsl", volumeDefines, 8);
		a_programs.scattering = QueueProgram("VolumetricFogLightScatteringCS.hlsl", scatteringDefines, 32);
		a_programs.integration = QueueProgram("VolumetricFogIntegrationCS.hlsl", volumeDefines, 9);
	}
}

struct ExponentialHeightFogPasses::Impl
{
	std::shared_ptr<const Fixed> fixed;
	// The near volume's, then the far volume's. A new extent is a new version, a new shape a new client.
	std::array<VolumeTextures, 2> volumes;
	std::unique_ptr<GraphResources::StructuredBuffer> directionalShadowLights;
	RenderGraph::Frame::DeclaredClient declaredClient;
	// What the last Prepass found. Before the client, whose key reads it.
	RenderGraph::Frame::Observed<FogSeen> observed{ "ExponentialHeightFog.Inputs" };
	std::shared_ptr<const Shape> shape;  // the newest client's
	// Written at Prepass and latched by the commit.
	std::optional<LatchData> pending;
	std::array<RenderGraph::Frame::TemporalHistory, 2> histories;
	bool ranLastFrame = false;
	const Shape* reportedUnbound = nullptr;  // the last shape Commit turned flags off for, logged once each
	// By volume. DCLF's draws get a volume only once a run wrote its bound version.
	std::optional<std::array<FogWrites, 2>> committedWrites;

	/** @brief Whether a submitted run wrote the bound versions of both integrated volumes. Render thread. */
	bool IntegratedWritten() const
	{
		const auto& adopted = RenderGraph::Frame::Revision::Adopted();
		return adopted.Written(volumes[0].integrated) && adopted.Written(volumes[1].integrated);
	}

	/** @brief After a submitted run. */
	void Executed()
	{
		const auto writes = std::exchange(committedWrites, std::nullopt);
		if (!writes)
			return;
		const bool before = IntegratedWritten();
		for (std::size_t i = 0; i < volumes.size(); ++i) {
			RenderGraph::Frame::NoteWritten(volumes[i].integrated, (*writes)[i].integrated);
			RenderGraph::Frame::NoteWritten(volumes[i].scatteringHistory, (*writes)[i].scatteringHistory);
			RenderGraph::Frame::NoteWritten(volumes[i].conservativeDepthHistory, (*writes)[i].depthHistory);
		}
		if (!before && IntegratedWritten())
			logger::info("[ORG] Exponential Height Fog: a run wrote the volumes at frame {}; DCLF reads them from the next Prepass",
				RenderGraph::FrameClock::BeginFrame());
	}

	/** @brief What VolumesWanted reads. */
	static RenderGraph::Frame::Dependencies VolumeDependencies()
	{
		const auto& fog = globals::features::exponentialHeightFog.settings;
		auto dependencies = RenderGraph::Frame::DependsOn(fog.enabled, fog.volumetricFogEnabled, fog.volumetricFogExtinctionScale, fog.fogDensity, fog.fogDensity2);
		for (const auto& dependency : ViewAtmospherePasses::Get().SharedVolumeDependencies())
			dependencies.push_back(dependency);
		return dependencies;
	}

	/** @brief Whether a revision's settings ask for the volumetric fog. */
	template <class Values>
	static bool FogWanted(const Values& a_values)
	{
		const auto& fog = globals::features::exponentialHeightFog.settings;
		return a_values.Get(fog.enabled) && a_values.Get(fog.volumetricFogEnabled) && a_values.Get(fog.volumetricFogExtinctionScale) > 0.0f &&
		       (a_values.Get(fog.fogDensity) > 0.0f || a_values.Get(fog.fogDensity2) > 0.0f);
	}

	/** @brief Whether the volumes exist: not while Atmosphere and Fog's shared volume replaces them. */
	static bool VolumesWanted(const RenderGraph::Frame::Inputs& a_in)
	{
		return FogWanted(a_in) && !ViewAtmospherePasses::Get().SharedVolumeAt(a_in);
	}

	void DeclareTextures()
	{
		using namespace RenderGraph::Frame;
		const auto& quality = globals::features::viewAtmosphere.settings;
		// While the volumes don't exist each is one texel. The ids stay published.
		const auto dependencies = DependsOn(Vars::DisplaySize(), quality.nearPixelSize, quality.nearSlices, quality.middlePixelSize, quality.middleSlices);
		// Atmosphere and Fog sets up first (the feature list's order), so its switch can be read here.
		if (ViewAtmospherePasses::Get().SharedVolumeDependencies().empty())
			RenderGraph::Fatal(ExponentialHeightFogPasses::kName, "Atmosphere and Fog must come before Exponential Height Fog in the feature list");
		const auto exists = ExistsWhen(VolumeDependencies(), &VolumesWanted);
		const auto sizeOf = [](const Inputs& a_in, bool a_far) {
			const auto& q = globals::features::viewAtmosphere.settings;
			const auto display = a_in.Get(Vars::DisplaySize());
			const auto sizes = ExponentialHeightFog::GridSizesFor(float2{ static_cast<float>(display.width), static_cast<float>(display.height) },
				a_in.Get(q.nearPixelSize), a_in.Get(q.nearSlices), a_in.Get(q.middlePixelSize), a_in.Get(q.middleSlices));
			return a_far ? sizes.farSize : sizes.nearSize;
		};
		for (const bool isFar : { false, true }) {
			auto& v = volumes[isFar];
			const auto volume = [&](const std::string& a_name, DXGI_FORMAT a_format, const GraphResources::Options& a_options) {
				return DeclareTexture3D(
					a_name, dependencies, [sizeOf, isFar, a_format](const Inputs& a_in) {
						const auto size = sizeOf(a_in, isFar);
						return CD3D11_TEXTURE3D_DESC(a_format, size.x, size.y, size.z, 1, kVolumeViews);
					},
					a_options, exists);
			};
			const auto depth = [&](const std::string& a_name, const GraphResources::Options& a_options) {
				return DeclareTexture2D(
					a_name, dependencies, [sizeOf, isFar](const Inputs& a_in) {
						const auto size = sizeOf(a_in, isFar);
						return CD3D11_TEXTURE2D_DESC(DXGI_FORMAT_R32_FLOAT, size.x, size.y, 1, 1, kVolumeViews);
					},
					a_options, exists);
			};
			const std::string prefix = isFar ? "ExponentialHeightFog::Far" : "ExponentialHeightFog::";
			const GraphResources::Options own{ .lifetime = GraphResources::Lifetime::Persistent };
			const GraphResources::Options history{ .lifetime = GraphResources::Lifetime::History };
			// Published once and read by other features' passes, so never aliased. Born zero, for a reader before the first run.
			const GraphResources::Options published{ .lifetime = GraphResources::Lifetime::Persistent, .birth = Birth::Zero() };
			v.vBuffer = volume(prefix + "VBufferA", DXGI_FORMAT_R16G16B16A16_FLOAT, own);
			v.scattering = volume(prefix + "LightScattering", DXGI_FORMAT_R32G32B32A32_FLOAT, own);
			v.scatteringHistory = volume(prefix + "LightScatteringHistory", DXGI_FORMAT_R32G32B32A32_FLOAT, history);
			v.integrated = volume(std::string(isFar ? ExponentialHeightFogPasses::kFarIntegratedId : ExponentialHeightFogPasses::kNearIntegratedId),
				DXGI_FORMAT_R16G16B16A16_FLOAT, published);
			v.conservativeDepth = depth(prefix + "ConservativeDepth", own);
			v.conservativeDepthHistory = depth(prefix + "ConservativeDepthHistory", history);
			PublishedResources::Publish(*v.integrated);
		}
		CD3D11_BUFFER_DESC bufferDesc(sizeof(Deferred::DirectionalShadowLightData), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Deferred::DirectionalShadowLightData));
		directionalShadowLights = std::make_unique<GraphResources::StructuredBuffer>(bufferDesc, 1, "ExponentialHeightFog::DirectionalShadowLights",
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient });
	}

	void DeclareClient()
	{
		using namespace RenderGraph::Frame;
		const auto& quality = globals::features::viewAtmosphere.settings;
		// No client while the shared volume replaces the volumes: ViewAtmosphere::IsPrepared keeps the fog's Prepass from staging.
		auto dependencies = VolumeDependencies();
		for (const auto& dependency : DependsOn(quality.nearPixelSize, quality.middlePixelSize, globals::features::ibl.settings.EnableIBL, observed.Var()))
			dependencies.push_back(dependency);
		declaredClient = RenderGraph::Frame::DeclareClient<Shape>(
			kClientId, std::move(dependencies),
			[this](const Inputs& a_in) -> std::optional<Shape> {
				if (!VolumesWanted(a_in))
					return std::nullopt;
				const auto& q = globals::features::viewAtmosphere.settings;
				const auto* seen = observed.Get(a_in);
				const auto sizes = ExponentialHeightFog::GridSizesFor({ 1.0f, 1.0f }, a_in.Get(q.nearPixelSize), 16, a_in.Get(q.middlePixelSize), 16);
				Shape key{ sizes.nearGroupReduce, sizes.farGroupReduce, seen ? *seen : FirstObservation() };
				// These ids are published at setup, for the session. A scene that disables IBL turns it off in the constants, so the binding
				// stays.
				const auto& ibl = globals::features::ibl;
				if (ibl.loaded && a_in.Get(ibl.settings.EnableIBL) != 0) {
					key.observed.inputs[kEnvIBL] = NamedSource(IBLPasses::kEnvId);
					key.observed.inputs[kSkyIBL] = NamedSource(IBLPasses::kSkyId);
				}
				if (globals::features::skylighting.loaded)
					key.observed.inputs[kProbes] = NamedSource(SkylightingPasses::kProbeArrayId);
				if (globals::features::physicalSky.loaded)
					key.observed.inputs[kPhysSkyTransmittance] = NamedSource(PhysicalSkyPasses::kTransmittanceLutId);
				if (globals::features::lightLimitFix.loaded) {
					key.observed.inputs[kLights] = NamedSource(LightCulling::kLightsId);
					key.observed.inputs[kLightList] = NamedSource(LightCulling::kLightIndexListId);
					key.observed.inputs[kLightGrid] = NamedSource(LightCulling::kLightGridId);
				}
				return key;
			},
			[this](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return MakeClient(a_shape, a_client); });
	}

	void Commit(const Shape& a_shape)
	{
		if (!pending)
			return;
		// Prepass built the constants for the newest shape, and this run can execute an older one. An input it does not bind has
		// handle 0, so its flag must go: the shader would read heap slot 0 as that input.
		LatchData data = *pending;
		std::uint32_t bound = 0;
		const auto bind = [&](std::uint32_t a_flags, auto... a_inputs) {
			if ((static_cast<bool>(a_shape.observed.inputs[a_inputs]) && ...))
				bound |= a_flags;
		};
		bind(ExponentialHeightFog::kFogDirectionalShadowMap, kDirectionalShadowMap);
		bind(ExponentialHeightFog::kFogConservativeDepth | ExponentialHeightFog::kFogPrevConservativeDepth, kDepth);
		bind(ExponentialHeightFog::kFogIBL, kEnvIBL, kSkyIBL);
		bind(ExponentialHeightFog::kFogSkylighting, kProbes);
		bind(ExponentialHeightFog::kFogLocalLights, kLights, kLightList, kLightGrid);
		bind(ExponentialHeightFog::kFogLocalShadowCache, kLocalShadows, kLocalShadowMaps);
		bind(ExponentialHeightFog::kFogEngineLocalShadows, kEngineShadowMaps);
		bind(ExponentialHeightFog::kFogTerrainShadows, kShadowHeights);
		bind(ExponentialHeightFog::kFogCloudShadows, kCloudShadows);
		bind(ExponentialHeightFog::kFogPhysSkyTransmittance, kPhysSkyTransmittance);
		bind(ExponentialHeightFog::kFogPhysSkyShadowVolume, kPhysSkyShadowVolume, kPhysSkyShadowMean);
		const std::uint32_t unbound = (data.fog.gridSizeAndFlags.w | data.fog.farGridSizeAndFlags.w) & ~bound;
		if (unbound && reportedUnbound != &a_shape) {
			reportedUnbound = &a_shape;
			logger::info("[ORG] Exponential Height Fog: this run executes a build without inputs its constants name (flags {:#x}); they are off for it",
				unbound);
		}
		data.fog.gridSizeAndFlags.w &= bound;
		data.fog.farGridSizeAndFlags.w &= bound;
		fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, data);
		pending.reset();
		// Only here is it known which shape a run executes, so only here what is copied into the histories.
		const auto& adopted = RenderGraph::Frame::Revision::Adopted();
		auto& writes = committedWrites.emplace();
		for (const bool isFar : { false, true }) {
			const auto& v = volumes[isFar];
			const bool runs = !isFar || a_shape.observed.farEnabled;
			if (runs) {
				for (const Step step : { Step::Depth, Step::Material, Step::Scattering, Step::Integration }) {
					const auto groups = FogGroups(v.Size(), step, isFar ? a_shape.farGroupReduce : a_shape.nearGroupReduce);
					fixed->gate->OpenDispatch(GateEntry(isFar, step), groups[0], groups[1], groups[2]);
				}
			}
			writes[isFar].integrated = adopted.Version(v.integrated);
			if (runs && a_shape.observed.temporal) {
				writes[isFar].scatteringHistory = adopted.Version(v.scatteringHistory);
				writes[isFar].depthHistory = adopted.Version(v.conservativeDepthHistory);
				histories[isFar].Written();
			} else {
				histories[isFar].Clear();
			}
		}
	}

	bool MakeClient(const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		const auto registered = std::make_shared<const Shape>(a_shape);
		const auto& seen = registered->observed;
		using RenderGraph::AnchorPasses::Dispatch;
		RenderGraph::AnchorPasses::Builder passes(FrameAnchors::Anchor::Prepass, kClientId, kOrder, fixed->latch, fixed->gate);
		passes.Add("upload", FrameAnchors::PassKind::Copy, [this] {
			return RenderGraph::AnchorPasses::MakeLatchCopy(
				{ { directionalShadowLights->Graph(), offsetof(LatchData, directionalShadow), sizeof(Deferred::DirectionalShadowLightData) } }, fixed->latch);
		});
		for (const bool isFar : { false, true }) {
			const auto& v = volumes[isFar];
			if (isFar && !seen.farEnabled) {
				// No fog.
				passes.Add(RenderGraph::AnchorPasses::ClearOf("far.clear", *v.integrated, { 0.0f, 0.0f, 0.0f, 1.0f }));
				break;
			}
			const auto& programs = fixed->programs[isFar];
			const std::string prefix = isFar ? "far." : "near.";
			const auto fog = Bind::Latch(offsetof(LatchData, fog));
			const auto input = [&](Input a_input) { return seen.inputs[a_input].Bound(); };
			// The far volume's shader leaves out local lights.
			const auto local = [&](Input a_input) { return isFar ? Bind::Unused() : input(a_input); };
			// Each list is its shader's resource list.
			passes.Add(Dispatch{
				.name = prefix + "depth",
				.program = ((isFar ? a_shape.farGroupReduce : a_shape.nearGroupReduce) ? programs.depthGroupReduce : programs.depth).Get(),
				.bindings = { Bind::Shared(), fog, Bind::Uav(*v.conservativeDepth), input(kDepth) },
				.gate = GateEntry(isFar, Step::Depth),
			});
			passes.Add(Dispatch{
				.name = prefix + "material",
				.program = programs.material.Get(),
				.bindings = { Bind::Shared(), fog, Bind::Uav(*v.vBuffer), Bind::Unused() },
				.gate = GateEntry(isFar, Step::Material),
			});
			passes.Add(Dispatch{
				.name = prefix + "scattering",
				.program = programs.scattering.Get(),
				.bindings = {
					Bind::Shared(),
					fog,
					Bind::Handle(fixed->linearSampler.Index()),
					Bind::Handle(fixed->shadowSampler.Index()),
					Bind::Srv(*v.vBuffer),
					input(kDirectionalShadowMap),
					Bind::Srv(*v.scatteringHistory),
					Bind::Srv(*v.conservativeDepth),
					Bind::Srv(*v.conservativeDepthHistory),
					Bind::Uav(*v.scattering),
					Bind::Srv(*directionalShadowLights),
					Bind::Unused(),  // the scene depth
					input(kEnvIBL),
					input(kSkyIBL),
					input(kProbes),
					input(kShadowHeights),
					input(kCloudShadows),
					input(kPhysSkyTransmittance),
					input(kPhysSkyShadowVolume),
					input(kPhysSkyShadowMean),
					local(kLights),
					local(kLightList),
					local(kLightGrid),
					local(kLocalShadows),
					local(kLocalShadowMaps),
					local(kEngineShadowMaps),
					Bind::Latch(offsetof(LatchData, engineShadows)),
				},
				.gate = GateEntry(isFar, Step::Scattering),
			});
			passes.Add(Dispatch{
				.name = prefix + "integration",
				.program = programs.integration.Get(),
				.bindings = { Bind::Shared(), fog, Bind::Srv(*v.scattering), Bind::Uav(*v.integrated), Bind::Unused() },
				.gate = GateEntry(isFar, Step::Integration),
			});
			if (seen.temporal)
				passes.Add(prefix + "history", FrameAnchors::PassKind::Copy, [registered, &v] { return std::make_shared<HistoryPass>(registered, v); });
		}
		a_client.id = kClientId;
		a_client.passes = passes.TakeOrFatal("Exponential Height Fog");
		a_client.registerResources = [this](org::RenderGraph& a_graph) {
			for (const auto& volume : volumes)
				volume.Register(a_graph);
			directionalShadowLights->Register(a_graph);
		};
		a_client.commit = [this, registered](const FrameAnchors::Point&) { Commit(*registered); };
		a_client.executed = [this](const FrameAnchors::Point&) { Executed(); };
		a_client.active = [this] { return pending.has_value(); };
		a_client.sharedConstants = true;
		a_client.gates = { fixed->gate };
		shape = registered;
		const auto nearSize = volumes[0].Size();
		const auto farSize = volumes[1].Size();
		logger::info("[ORG] Exponential Height Fog: a client for the next revision (near volume now {}x{}x{}, far {}x{}x{}{}, {})", nearSize.x, nearSize.y, nearSize.z,
			farSize.x, farSize.y, farSize.z, seen.farEnabled ? "" : " off", seen.temporal ? "temporal" : "no history");
		return true;
	}
};

ExponentialHeightFogPasses::ExponentialHeightFogPasses() = default;
ExponentialHeightFogPasses::~ExponentialHeightFogPasses() = default;

void ExponentialHeightFogPasses::Setup()
{
	if (!BeginSetup())
		return;
	auto fixed = std::make_shared<Fixed>();
	QueuePrograms(fixed->programs[0], false);
	QueuePrograms(fixed->programs[1], true);
	fixed->linearSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
	fixed->shadowSampler = ShaderBindings::CreateSamplerFromD3D11(ExponentialHeightFog::ShadowSamplerDesc());
	fixed->latch = RenderGraph::MakeLatch("cs.exp-height-fog.latch", static_cast<std::uint32_t>(sizeof(LatchData)));
	fixed->gate = RenderGraph::RunGate::Create("cs.exp-height-fog.gate", 2 * static_cast<std::uint32_t>(Step::Count));
	auto made = std::make_unique<Impl>();
	made->fixed = std::move(fixed);
	made->DeclareTextures();
	made->DeclareClient();
	impl = std::move(made);
	logger::info("[ORG] Exponential Height Fog: the volumetric fog runs on the render graph; its volumes and client follow the frame revisions");
}

bool ExponentialHeightFogPasses::VolumesOn() const
{
	return Impl::FogWanted(RenderGraph::Frame::Revision::Adopted()) && !ViewAtmospherePasses::Get().SharedVolumeActive();
}

bool ExponentialHeightFogPasses::Prepass()
{
	if (!IsActive())
		return false;
	auto& fog = globals::features::exponentialHeightFog;
	impl->pending.reset();

	if (!VolumesOn()) {
		impl->ranLastFrame = false;
		return false;
	}

	// A missing input is fatal when the graph should always have it. One that is not written yet gets no binding and no flag. IBL,
	// Skylighting, the transmittance LUT and the light lists are in the client's key.
	FogSeen seen;
	seen.temporal = Util::GetTemporal();

	ExponentialHeightFog::ConstantInputs inputs;
	inputs.sizes.nearSize = impl->volumes[0].Size();
	inputs.sizes.farSize = impl->volumes[1].Size();

	seen.inputs[kDepth] = SceneDepth(Util::GetCurrentSceneDepthSRV(true));
	if (!seen.inputs[kDepth])
		Fatal("the scene depth is missing or is not the graph's");

	LatchData data{};
	// The map is null unless this frame drew the shadow mask.
	const auto shadow = Deferred::LatchDirectionalShadow();
	data.directionalShadow = shadow.light;
	if (shadow.map) {
		seen.inputs[kDirectionalShadowMap] = ShadowMap(shadow.map, "cs.exp-height-fog.directional-shadow-map");
		if (!seen.inputs[kDirectionalShadowMap])
			Fatal("the directional shadow map cannot be imported");
		inputs.directionalShadow = true;
	}

	// Without the sky the shader skips terrain and cloud shadows, and Cloud Shadows binds nothing.
	const bool skyless = Util::IsInterior() || globals::state->isMapMenuOpen || Snapshot::Core().hideSky;

	auto& terrainShadows = globals::features::terrainShadows;
	// Not before the first heightmap.
	if (terrainShadows.loaded && !skyless && TerrainShadowsPasses::Get().HasHeightmap()) {
		seen.inputs[kShadowHeights] = NamedSource(TerrainShadowsPasses::kShadowHeightId);
		inputs.terrainShadows = true;
	}

	auto& cloudShadows = globals::features::cloudShadows;
	if (cloudShadows.loaded && !skyless) {
		seen.inputs[kCloudShadows] = NamedSource(CloudShadowsPasses::kOcclusionId);
		// The binding stays while the occlusion holds another sky's clouds. Only the flag goes, so the client doesn't change.
		inputs.cloudShadows = cloudShadows.OcclusionCurrent();
	}

	auto& physicalSky = globals::features::physicalSky;
	if (physicalSky.loaded) {
		inputs.physSkyTransmittance = true;
		// Not before a cloud run wrote them.
		if (physicalSky.VolumetricCloudsEnabled() && VolumetricCloudsPasses::OutputsWritten()) {
			seen.inputs[kPhysSkyShadowVolume] = NamedSource(VolumetricCloudsPasses::kShadowVolumeId);
			seen.inputs[kPhysSkyShadowMean] = NamedSource(VolumetricCloudsPasses::kCloudShadowMeanId);
			inputs.physSkyShadowVolume = true;
		}
	}

	auto& lightLimitFix = globals::features::lightLimitFix;
	if (lightLimitFix.loaded) {
		inputs.localLights = true;
		if (lightLimitFix.IsLocalShadowCacheActive() && lightLimitFix.LocalShadowsOnGraph()) {
			seen.inputs[kLocalShadows] = NamedSource(LocalShadowsPasses::kDataId);
			seen.inputs[kLocalShadowMaps] = NamedSource(LocalShadowsPasses::kCacheId, true);
			inputs.localShadows = true;
		}
		if (auto* view = ExponentialHeightFog::EngineLocalShadowMaps()) {
			data.engineShadows = lightLimitFix.DrawnShadowLights();
			seen.inputs[kEngineShadowMaps] = ShadowMap(view, "cs.exp-height-fog.engine-shadow-maps");
			if (!seen.inputs[kEngineShadowMaps])
				Fatal("the engine's shadow maps cannot be imported");
			inputs.engineLocalShadows = true;
		}
	}

	// The far extent depends only on the settings and near plane.
	bool farEnabled = false;
	fog.BuildConstants(inputs, farEnabled);
	seen.farEnabled = farEnabled;

	// New inputs make a client for the next revision. This frame runs the one it has.
	impl->observed.Observe(seen);
	if (!impl->shape)
		Fatal("a world frame has the volumes on but no client");
	// As the client binds them.
	const auto& bound = impl->shape->observed.inputs;
	inputs.ibl = bound[kEnvIBL] && bound[kSkyIBL] && !globals::features::ibl.IsDisabledForCurrentScene();
	inputs.skylighting = static_cast<bool>(bound[kProbes]);

	inputs.temporal = impl->shape->observed.temporal;
	inputs.historyValid = inputs.temporal && impl->histories[0].Valid() && impl->volumes[0].HistoryWritten();
	inputs.historyValidFar = inputs.temporal && impl->histories[1].Valid() && impl->volumes[1].HistoryWritten();
	data.fog = fog.BuildConstants(inputs, farEnabled);
	impl->pending = data;

	impl->ranLastFrame = true;
	return true;
}

bool ExponentialHeightFogPasses::Readable() const
{
	// VolumesOn as well: a revision can turn the volumes off before the next Prepass.
	return IsActive() && impl->shape && impl->ranLastFrame && VolumesOn() && impl->IntegratedWritten();
}

std::optional<std::pair<std::uint32_t, std::uint32_t>> ExponentialHeightFogPasses::Slices() const
{
	if (!Readable())
		return std::nullopt;
	return std::pair{ impl->volumes[0].Size().z, impl->volumes[1].Size().z };
}
