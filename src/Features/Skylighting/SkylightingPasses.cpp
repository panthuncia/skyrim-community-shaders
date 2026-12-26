#include "SkylightingPasses.h"
#include "Snapshot/EngineReads.h"

#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameClock.h"

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Deferred.h"
#include "EnginePorts/Targets/TargetRef.h"
#include "Features/Skylighting.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RasterProgram.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"

#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/ExternalTextureResource.h>
#include <rhi_helpers.h>

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>
#include <type_traits>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.skylighting";
	constexpr const char* kShader = "Skylighting/UpdateProbesCS.hlsl";
	// The engine targets' clear shader: depth 1.0 from the vertex stage and an Always test.
	constexpr const char* kClearShader = "RenderGraph/EngineClear.hlsl";
	constexpr auto kVolumes = static_cast<std::size_t>(SkylightingPasses::Volume::Count);
	// The probe update, the occlusion map's clear and the zenith capture's copy. A reset is a new version of the volumes, born
	// in the reset state on the revision lane, so it has no pass.
	constexpr std::uint32_t kUpdateEntry = 0;
	constexpr std::uint32_t kClearEntry = 1;
	constexpr std::uint32_t kZenithEntry = 2;
	constexpr std::uint32_t kGateEntries = 3;

	/** @brief The probe update's imports: the client's key. Another texture registers the client again with the next revision. */
	struct Imports
	{
		FrameAnchors::Texture occlusion, shadowCascades, esramShadows;

		explicit operator bool() const { return occlusion && shadowCascades && esramShadows; }
		bool operator==(const Imports&) const = default;
	};

	/** @brief As UpdateProbesShadows in UpdateProbesCS.hlsl: float4 rows, tightly packed. */
	struct Shadows
	{
		float shadowProj[32];     // column_major, as stored
		float splitDistances[4];  // end xy, start zw
	};
	static_assert(sizeof(Shadows) == 9 * 16);

	template <class T>
	void CopyBytes(T& a_out, const void* a_in)
	{
		static_assert(std::is_trivially_copyable_v<T>);
		std::memcpy(&a_out, a_in, sizeof(T));
	}

	/** @brief The sun's shadow projections and splits. Zero without shadow maps. */
	Shadows MakeShadows(const Skylighting& a_feature)
	{
		Shadows shadows{};
		Deferred::DirectionalShadowLightData light{};
		if (a_feature.shadowCascadeSRV && globals::deferred->GetDirectionalShadowLightData(light)) {
			CopyBytes(shadows.shadowProj, &light.ShadowProj);
			shadows.splitDistances[0] = light.EndSplitDistances.x;
			shadows.splitDistances[1] = light.EndSplitDistances.y;
			shadows.splitDistances[2] = light.StartSplitDistances.x;
			shadows.splitDistances[3] = light.StartSplitDistances.y;
		}
		return shadows;
	}

	// In list order.
	struct UpdateProbesBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Handle occlusion, shadowCascades, esramShadows, zenith;
		ShaderBindings::Handle volumes[kVolumes];
		ShaderBindings::Handle comparisonSampler;
		ShaderBindings::Handle shadows;
	};

	constexpr std::uint32_t kGroupX = 8, kGroupY = 8;

	/** @brief Made at Setup and kept. The pass copies what it uses when it is made. */
	struct Resources
	{
		std::uint32_t groups[3]{};
		RenderGraph::Programs::Fixed<ComputeProgram> program;
		org::OwnedDescriptorBinding sampler;
		// Declared on the reset count: a reset is a new version of each, adopted with its revision.
		std::array<RenderGraph::Frame::DeclaredTexture3D, kVolumes> volumes;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
		// The sky occlusion map, and the zenith capture copied from it on zenith frames.
		std::unique_ptr<GraphResources::Texture2D> occlusion, zenith;
		RenderGraph::Programs::Fixed<RasterProgram> clearProgram;
	};

	/** @brief This frame's shadow data, on a frame that updates. */
	struct ClientState
	{
		std::optional<Shadows> pending;
		// The next run clears the map after the update read it.
		bool clearOcclusion = false;
		// This frame's map is the zenith capture, so the next run copies it before the update.
		bool copyZenith = false;
		// A run with the clear executed, so the map holds no unwritten memory and the update may read it.
		bool mapCleared = false;
		/** @brief What the last commit opened, until its stage is submitted. */
		struct Opened
		{
			bool zenith = false, clear = false, update = false;
		} opened;
	};

	/**
	* @brief The shadow cascades' view the last shadow mask draw bound, as the last Update saw it: an engine depth
	* target, or a view that is none, which the key imports.
	*/
	struct CascadesSeen
	{
		std::uint32_t depth = UINT32_MAX;  // the engine depth target, UINT32_MAX for none
		winrt::com_ptr<ID3D11ShaderResourceView> other;

		bool operator==(const CascadesSeen& a_other) const { return depth == a_other.depth && other.get() == a_other.other.get(); }
	};

	struct ClearBindings
	{
		org::DeclaredViewToken depth;
	};

	struct ClearFrame
	{
		std::shared_ptr<const RasterProgram> program;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		std::uint32_t width = 0, height = 0;
	};

	/**
	* @brief Clears the map to 1.0 after the update read it, so DCLF's next shadow epoch draws into an empty map. The commit opens
	* it on the runs Update queued.
	*/
	class OcclusionClearPass final : public org::TypedRenderGraphPass<OcclusionClearPass, ClearFrame, ClearBindings>
	{
	public:
		explicit OcclusionClearPass(const Resources& a_resources) :
			map(RenderGraph::AnchorPasses::TextureOf(*a_resources.occlusion))
		{
			frame.program = a_resources.clearProgram.Get();
			frame.gate = a_resources.gate;
			frame.width = a_resources.occlusion->Desc().Width;
			frame.height = a_resources.occlusion->Desc().Height;
		}

		ClearBindings Declare(org::PassBuilder& a_builder) { return { a_builder.DepthReadWrite(map).View() }; }

		void Revision(std::vector<std::uint64_t>& a_out) const
		{
			FrameAnchors::RevisionOf(a_out, frame.program.get(), frame.gate.get());
		}

		ClearFrame Prepare(const ClearBindings&, const org::PassPrepareContext&) const { return frame; }

		static void Record(const ClearBindings& a_bindings, const ClearFrame& a_frame, org::PassRecordContext& a_recording)
		{
			if (!a_frame.program)
				return;
			// The map is Skylighting's alone, so its render pass clears it with the load op, whatever the gated draw does.
			const RasterProgram::Depth depth{ .view = &a_bindings.depth, .readOnly = false, .load = rhi::LoadOp::Clear, .clear = 1.0f };
			RasterProgram::DrawDesc draw{};
			draw.depth = &depth;
			draw.viewport = { .x = 0, .y = 0, .width = a_frame.width, .height = a_frame.height };
			draw.debugName = "Skylighting::OcclusionClear";
			draw.indirect = &a_frame.gate->Latch();
			draw.indirectOffset = a_frame.gate->Offset(kClearEntry);
			a_frame.program->Draw(a_recording, draw);
		}

	private:
		FrameAnchors::Texture map;
		ClearFrame frame;
	};

	D3D11_TEXTURE3D_DESC VolumeDesc(const std::uint32_t (&a_dims)[3], DXGI_FORMAT a_format)
	{
		return { .Width = a_dims[0],
			.Height = a_dims[1],
			.Depth = a_dims[2],
			.MipLevels = 1,
			.Format = a_format,
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = 0 };
	}
}

struct SkylightingPasses::Impl
{
	std::shared_ptr<Resources> resources;
	std::shared_ptr<ClientState> state;
	RenderGraph::Frame::DeclaredClient client;
	// The client's key reads it. The occlusion map is the graph's twin and the ESRAM shadows an engine target, both stable.
	RenderGraph::Frame::Observed<CascadesSeen> cascades{ "Skylighting.ShadowCascades" };

	/** @brief The imports for what a revision carries. Empty fields when one is missing. */
	Imports ImportsFor(const CascadesSeen& a_cascades) const
	{
		auto shadowCascades = a_cascades.depth != UINT32_MAX ? FrameAnchors::EngineTexture(FrameAnchors::Depth(a_cascades.depth)) :
		                                                       FrameAnchors::ImportDepthView("cs.skylighting.shadow-cascades", a_cascades.other.get());
		auto esramShadows = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM));
		return Imports{ RenderGraph::AnchorPasses::TextureOf(*resources->occlusion), std::move(shadowCascades), std::move(esramShadows) };
	}

	/** @brief Notes this frame's shadow cascades, the shadow mask's t4. False when an input is missing. A change registers the client again with the next revision. */
	bool ResolveInputs(ID3D11ShaderResourceView* a_cascades)
	{
		CascadesSeen seen;
		seen.depth = FrameAnchors::EngineDepthOf(a_cascades);
		if (seen.depth == UINT32_MAX)
			seen.other.copy_from(a_cascades);
		if (!a_cascades)
			return false;
		cascades.Observe(seen);
		return static_cast<bool>(ImportsFor(seen));
	}

	/**
	* @brief The registration for a_imports: the zenith copy, the gated probe update and the occlusion map's clear. False, logged,
	* when a step cannot be made, which the declaration makes fatal.
	*/
	bool MakeClient(const Imports& a_imports, FrameAnchors::ClientDesc& a_client) const
	{
		namespace AnchorPasses = RenderGraph::AnchorPasses;
		// The zenith copy, then the update at -1, before IBL. The clear at 0 touches nothing IBL uses.
		AnchorPasses::Builder builder(FrameAnchors::Anchor::Prepass, kClientId, -2, resources->latch, resources->gate);
		// The zenith frame's map, copied before the update reads it and before the clear empties it. A gate, not a revision.
		const auto& map = *resources->occlusion;
		auto zenithCopy = AnchorPasses::CopyOf("copy-zenith", map, *resources->zenith, map.Desc().Width, map.Desc().Height);
		zenithCopy.gate = kZenithEntry;
		builder.Add(std::move(zenithCopy));
		// The commit opens it on frames that update. The volumes are declared through their slots, so a new version needs no build.
		// The shader reads the cascades as one Texture2DArray, so they take the whole-array view.
		using AnchorPasses::Bind;
		std::vector<Bind> probeBindings{ Bind::Shared(), Bind::Srv(a_imports.occlusion), Bind::SrvArray(a_imports.shadowCascades),
			Bind::SrvArray(a_imports.esramShadows), Bind::Srv(*resources->zenith) };
		for (const auto& volume : resources->volumes)
			probeBindings.push_back(Bind::Uav(*volume));
		probeBindings.push_back(Bind::Handle(resources->sampler.Index()));
		probeBindings.push_back(Bind::Constants(0));
		builder.Add(AnchorPasses::Dispatch{ .name = "update-probes", .program = resources->program.Get(), .bindings = std::move(probeBindings), .gate = kUpdateEntry });
		builder.Add("clear-occlusion", FrameAnchors::PassKind::Render, [resources = resources]() -> std::shared_ptr<org::RenderPass> {
			return std::make_shared<OcclusionClearPass>(*resources);
		});  // count from the gate's clear entry, depth loaded
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal("Skylighting");
		a_client.sharedConstants = true;
		a_client.gates = { resources->gate };
		a_client.registerResources = [resources = resources](org::RenderGraph& a_graph) {
			for (const auto& volume : resources->volumes)
				volume->Register(a_graph);
		};
		// Every run closes the gate first, so other frames dispatch and draw nothing.
		a_client.active = [state = state] { return state->pending.has_value() || state->clearOcclusion || state->copyZenith; };
		a_client.commit = [state = state, resources = resources](const FrameAnchors::Point&) {
			// The map holds the zenith capture this frame only. A clear stays due until it is submitted.
			state->opened = { .zenith = std::exchange(state->copyZenith, false), .clear = state->clearOcclusion, .update = state->pending.has_value() };
			if (state->opened.zenith)
				resources->gate->OpenDraw(kZenithEntry);
			if (state->opened.clear)
				resources->gate->OpenDraw(kClearEntry);
			if (!state->pending)
				return;
			resources->latch->WriteValue(RenderGraph::RunGate::Current(), 0, *state->pending);
			resources->gate->OpenDispatch(kUpdateEntry, resources->groups[0], resources->groups[1], resources->groups[2]);
			state->pending.reset();
		};
		a_client.executed = [state = state](const FrameAnchors::Point&) {
			const auto done = std::exchange(state->opened, {});
			if (done.clear) {
				state->clearOcclusion = false;
				state->mapCleared = true;
			}
			if (done.zenith)
				globals::features::skylighting.NoteZenithCopied();
			if (done.update)
				globals::features::skylighting.NoteProbesUpdated();
		};
		logger::info("[ORG] Skylighting: a client for the next revision (occlusion {}, shadow cascades {}, ESRAM shadows {})", a_imports.occlusion.Id(),
			a_imports.shadowCascades.Id(), a_imports.esramShadows.Id());
		return true;
	}
};

SkylightingPasses::SkylightingPasses() = default;
SkylightingPasses::~SkylightingPasses() = default;

void SkylightingPasses::Setup(const Skylighting& a_feature, const D3D11_TEXTURE2D_DESC& a_map, DXGI_FORMAT a_dsvFormat)
{
	if (!BeginSetup())
		return;

	const auto& dims = a_feature.probeArrayDims;
	auto next = std::make_unique<Impl>();
	next->state = std::make_shared<ClientState>();
	auto resources = std::make_shared<Resources>();
	resources->groups[0] = Util::DivideRoundUp(dims[0], kGroupX);
	resources->groups[1] = Util::DivideRoundUp(dims[1], kGroupY);
	resources->groups[2] = dims[2];
	resources->program = RenderGraph::Programs::Queue("Skylighting", ComputeProgram::Desc{ .source = kShader, .constantWords = ShaderBindings::Words<UpdateProbesBlock>() });
	resources->sampler = ShaderBindings::CreateSampler({ .compareEnable = true, .compareOp = rhi::CompareOp::LessEqual, .reduction = rhi::ReductionMode::Comparison });
	resources->latch = RenderGraph::MakeLatch("cs.skylighting.latch", static_cast<std::uint32_t>(sizeof(Shadows)));
	resources->gate = RenderGraph::RunGate::Create("cs.skylighting.gate", kGateEntries);
	if (!resources->sampler)
		Fatal("the probe update's sampler could not be made");
	// Drawn by DCLF's shadow epoch, which names its targets by their D3D11 texture and depth view.
	D3D11_TEXTURE2D_DESC mapDesc = a_map;
	mapDesc.MipLevels = 1;
	mapDesc.ArraySize = 1;
	mapDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	mapDesc.MiscFlags = 0;
	resources->occlusion = std::make_unique<GraphResources::Texture2D>(mapDesc, std::string(kOcclusionId),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = GraphResources::Export::DSV });
	// Holds the last zenith capture. Nothing reads it before the first copy (Skylighting::zenith).
	resources->zenith = std::make_unique<GraphResources::Texture2D>(mapDesc, std::string(kZenithId),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
	if (!resources->occlusion->D3D11() || !resources->occlusion->DSV() || !*resources->zenith)
		Fatal(fmt::format("the sky occlusion map or the zenith map could not be made (format {})", static_cast<int>(a_map.Format)));
	// The shadow pipelines are built for the format of the engine's precipitation mask.
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
	resources->occlusion->DSV()->GetDesc(&dsvDesc);
	if (dsvDesc.Format != a_dsvFormat)
		Fatal(fmt::format("the sky occlusion map's depth view is in format {}, the target's is {}", static_cast<int>(dsvDesc.Format), static_cast<int>(a_dsvFormat)));
	RasterProgram::Desc clearDesc{ .pixelSource = kClearShader, .vertexSource = kClearShader, .vertexEntry = L"VSMain", .commonDefines = false };
	clearDesc.pixelEntry = L"PSDepth";
	clearDesc.depthFormat = rhi::helpers::ToRHI(a_dsvFormat);
	clearDesc.depth = { .depthEnable = true, .depthWrite = true, .depthFunc = rhi::CompareOp::Always };
	resources->clearProgram = RenderGraph::Programs::Queue("Skylighting", std::move(clearDesc));
	// Every version of the volumes, the first and each reset's, is born in the reset state on the revision lane: unit SH (fully
	// unoccluded), no accumulated frames, all 32 history bits lit so a reset does not fade in, full visibility, unknown coverage.
	namespace RF = RenderGraph::Frame;
	const float unitSH = std::sqrt(4.0f * std::numbers::pi_v<float>);
	const RF::Birth allBitsLit = RF::Birth::Fill([](std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t a_rows, std::uint32_t a_depth,
													 std::uint32_t a_rowPitch, std::byte* a_texels) {
		std::memset(a_texels, 0xFF, static_cast<std::size_t>(a_rowPitch) * a_rows * a_depth);
		return true;
	});
	const std::pair<RF::Birth, std::string_view> volumeBirth[kVolumes] = {
		{ RF::Birth::Value({ unitSH, 0.0f, 0.0f, 0.0f }), "probes" },
		{ RF::Birth::Zero(), "accumulated frames" },
		{ allBitsLit, "shadow bitmask" },
		{ RF::Birth::Value({ 1.0f, 1.0f, 1.0f, 1.0f }), "shadow visibility" },
		{ RF::Birth::Value({ static_cast<float>(Skylighting::COVERAGE_UNKNOWN), 0.0f, 0.0f, 0.0f }), "coverage" },
	};
	constexpr std::pair<DXGI_FORMAT, std::string_view> volumeInfo[kVolumes] = {
		{ DXGI_FORMAT_R16G16B16A16_FLOAT, kProbeArrayId },
		{ DXGI_FORMAT_R8_UINT, kAccumFramesId },
		{ DXGI_FORMAT_R32_UINT, kShadowBitmaskId },
		{ DXGI_FORMAT_R8_UNORM, kShadowVisibilityId },
		{ DXGI_FORMAT_R8_UINT, kCoverageId },
	};
	// Declared on the reset count (Skylighting::resets): each reset is a new version of every volume, adopted with its revision. No shader
	// reads or writes them in an interior cell, so there each is one texel, and leaving it makes new ones in the reset state.
	const auto& resets = a_feature.resets;
	const std::array<std::uint32_t, 3> extent{ dims[0], dims[1], dims[2] };
	for (std::size_t i = 0; i < kVolumes; ++i) {
		const DXGI_FORMAT format = volumeInfo[i].first;
		const GraphResources::Options volumeOptions{ .lifetime = GraphResources::Lifetime::History, .birth = volumeBirth[i].first };
		resources->volumes[i] = RF::DeclareTexture3D(
			std::string(volumeInfo[i].second), RF::DependsOn(resets, RF::Vars::Interior()),
			[extent, format](const RF::Inputs& a_in) {
				const bool interior = a_in.Get(RF::Vars::Interior());
				const std::uint32_t size[3]{ interior ? 1u : extent[0], interior ? 1u : extent[1], interior ? 1u : extent[2] };
				return VolumeDesc(size, format);
			},
			volumeOptions, [&resets](const RF::Inputs& a_in) -> std::uint64_t { return a_in.Get(resets); });
		const auto& volume = resources->volumes[i];
		if (!volume || !*volume)
			Fatal(fmt::format("{} could not be made", volumeInfo[i].second));
	}
	next->resources = resources;

	// Readers take them by id, ordered after the update. Published once, for the session: readers follow the versions.
	PublishedResources::Publish(*resources->occlusion);
	PublishedResources::Publish(*resources->zenith);
	PublishedResources::Publish(*resources->volumes[static_cast<std::size_t>(Volume::ProbeArray)]);
	PublishedResources::Publish(*resources->volumes[static_cast<std::size_t>(Volume::ShadowVisibility)]);
	PublishedResources::Publish(*resources->volumes[static_cast<std::size_t>(Volume::Coverage)]);
	// The client follows the shadow cascades the last Update found. Before the first, there is none.
	auto* made = next.get();
	next->client = RF::DeclareClient<Imports>(
		kClientId, RF::DependsOn(next->cascades.Var()),
		[made](const RF::Inputs& a_in) -> std::optional<Imports> {
			const auto* seen = made->cascades.Get(a_in);
			if (!seen)
				return std::nullopt;
			auto imports = made->ImportsFor(*seen);
			if (!imports)
				return std::nullopt;
			return imports;
		},
		[made](const Imports& a_imports, FrameAnchors::ClientDesc& a_client) { return made->MakeClient(a_imports, a_client); });
	impl = std::move(next);
	logger::info("[ORG] Skylighting: the probe update runs on the render graph at the Prepass anchor ({}x{}x{}); its client and volumes follow the frame revisions",
		dims[0], dims[1], dims[2]);
}

bool SkylightingPasses::VolumesExist() const
{
	return IsActive() && !RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::Interior());
}

bool SkylightingPasses::ZenithReady() const
{
	// The map holds unwritten memory until a run with the clear has executed. From then on the copy is in the frame's graph too: an
	// adopted client stays in it.
	return IsActive() && impl->state->mapCleared;
}

const GraphResources::Texture2D* SkylightingPasses::OcclusionMap() const
{
	return impl ? impl->resources->occlusion.get() : nullptr;
}

void SkylightingPasses::Update(const Skylighting& a_feature)
{
	if (!IsActive())
		return;
	auto& state = *impl->state;
	// A reset is a new version of the volumes, adopted with the reset count (QueueReset) and born in the reset state.
	// Until a run with the clear has executed, the map holds unwritten memory, so the update waits.
	// Without an input the gate stays closed and the volumes hold this frame. Outside, the volumes come with a later revision than the
	// frame that left the interior, and there is nothing to update before it.
	if (impl->ResolveInputs(a_feature.shadowCascadeSRV) && state.mapCleared && VolumesExist())
		state.pending = MakeShadows(a_feature);
	// ZenithReady held when this frame's capture was taken, so the map holds it.
	state.copyZenith = a_feature.zenithFrame;
	state.clearOcclusion = true;
}

void SkylightingPasses::ClearFirstMap()
{
	if (IsActive() && !impl->state->mapCleared)
		impl->state->clearOcclusion = true;
}

void SkylightingPasses::QueueReset(Skylighting& a_feature)
{
	if (!IsActive())
		return;
	a_feature.resets = a_feature.resets.Get() + 1u;
	logger::info("[ORG] Skylighting: the probe volumes reset on the render graph (reset {}: new versions with the next revision)", a_feature.resets.Get());
}
