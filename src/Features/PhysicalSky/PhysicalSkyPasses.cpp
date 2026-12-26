// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/PhysicalSky/PhysicalSkyPasses.h"
#include "RenderGraph/Fatal.h"

#include "Buffer.h"
#include "Deferred.h"
#include "DeferredComposite.h"
#include "EnginePorts/Targets/TargetRef.h"
#include "EnginePorts/Textures/NullTextures.h"
#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/DynamicCubemaps.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"
#include "Features/ViewAtmosphere.h"
#include "Features/ViewAtmosphere/ViewAtmosphereReflection.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/DepthViewSource.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameClock.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "State.h"
#include "Utils/Game.h"

#include <Render/LatchBlock.h>
#include <Resources/GloballyIndexedResource.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

namespace
{
	constexpr const char* kLutsClientId = "cs.physical-sky.luts";
	constexpr const char* kPrepassClientId = "cs.physical-sky";
	constexpr const char* kCompositeClientId = "cs.physical-sky.composite";
	constexpr const char* kDeferredClientId = "cs.deferred";
	constexpr const char* kLutShader = "PhysicalSky/LutGen.cs.hlsl";
	constexpr const char* kDiskPhaseShader = "PhysicalSky/DiskPhaseLut.cs.hlsl";
	constexpr const char* kShadowAccumShader = "PhysicalSky/ShadowAccum.cs.hlsl";
	constexpr const char* kApplyApShader = "PhysicalSky/ApplyAerialPerspectiveCS.hlsl";

	// The Prepass gate's entries: the full and the half resolution AP shadow, then the sky tail.
	constexpr std::uint32_t kShadowFullEntry = 0;
	constexpr std::uint32_t kShadowHalfEntry = 1;
	constexpr std::uint32_t kSkyTailEntry = 2;
	constexpr std::uint32_t kPrepassEntries = 3;
	// ShadowAccum's push block: the shared handles, depth, shadow map, light latch (two), heights, cloud shadow, shadow volume,
	// output and sampler.
	constexpr std::uint32_t kShadowAccumWords = 4 + 1 + 1 + 2 + 1 + 1 + 1 + 1 + 1;
	// LutGen's SKY_TAIL: LutGen's, then the cloud shadow volume, its mean and the cloud diffuse transport.
	constexpr std::uint32_t kSkyTailWords = 4 + 3 + 1 + 3 + 3;
	// ApplyAerialPerspectiveCS's: the shared handles, kMAIN, depth, five Physical Sky textures and SampSv.
	constexpr std::uint32_t kApplyApWords = 4 + 1 + 1 + 5 + 1;
	// Before the fog, which reads none of it, so only the order key decides.
	constexpr std::int32_t kPrepassOrder = 200;
	// After cs.deferred's composite (order 0). Both write kMAIN, so the graph orders them anyway.
	constexpr std::int32_t kCompositeOrder = 10;

	/**
	* @brief The AP shadow pass's latch (PhysicalSky/ApShadow.hlsli). The light's bytes,
	* then the light count and the clear flag ShadowAccum's ORG build reads.
	*/
	struct ShadowLatch
	{
		Deferred::DirectionalShadowLightData light{};
		std::uint32_t lightCount = 0;
		std::uint32_t clear = 0;
		std::uint32_t pad[2]{};
	};
	static_assert(sizeof(Deferred::DirectionalShadowLightData) == 352 && offsetof(ShadowLatch, lightCount) == 352 && sizeof(ShadowLatch) == 368,
		"PhysicalSky/ApShadow.hlsli's latch layout");

	/** @brief What the AP shadow and the sky tail read besides their own textures: the Prepass client's key. */
	struct ShadowInputs
	{
		FrameAnchors::Texture shadowMap;  // null when the frame drew no shadow mask
		std::string terrain;              // Terrain Shadows' published heights, empty for none
		std::string cloud;                // Cloud Shadows' last layer, published, empty for none
		bool clouds = false;              // the volumetric clouds' shadow volume and mean, read by their ids
		bool transport = false;           // the reflection medium's cloud diffuse transport, with the clouds only

		bool operator==(const ShadowInputs&) const = default;
	};

	/** @brief What the AP composite reads: the composite client's key. */
	struct CompositeInputs
	{
		std::uint32_t main = 0;  // the engine target the graph composite writes
		bool depth = false;      // with Dynamic Cubemaps only
		bool clouds = false;     // the clouds' reprojected targets and lightning channels, read by their ids

		bool operator==(const CompositeInputs&) const = default;
	};

	/**
	* @brief What the last Prepass found for the AP shadow that is not a frame variable: its inputs without the shadow
	* map, and the shadow map as an engine depth target or another view. The Prepass client's key imports it.
	*/
	struct ShadowSeen
	{
		ShadowInputs inputs;                     // shadowMap left empty
		RenderGraph::DepthViewSource shadowMap;  // empty when the frame drew no shadow mask

		bool operator==(const ShadowSeen&) const = default;

		/** @brief The inputs, with the shadow map imported. The engine depth's slot never changes. */
		ShadowInputs Resolved() const
		{
			auto resolved = inputs;
			resolved.shadowMap = shadowMap.Resolve("cs.physical-sky.directional-shadow-map");
			return resolved;
		}
	};

	/**
	* @brief Whether this frame's readers bind the volumetric clouds' outputs: the adopted revision has the clouds on, and a run of
	* the cloud client wrote the bound versions. Their ids are published at setup, for the session.
	*/
	bool CloudsOnGraph(const PhysicalSky& a_feature)
	{
		return a_feature.VolumetricCloudsEnabled() && VolumetricCloudsPasses::OutputsWritten();
	}

	using Lut = PhysicalSkyPasses::Lut;
	constexpr auto kLutCount = static_cast<std::size_t>(Lut::Count);
	// Gate entries: the four LutGen dispatches in LUTGEN order, then the disk phase LUT.
	constexpr std::uint32_t kLutGenEntries = 4;
	constexpr std::uint32_t kDiskPhaseEntry = 4;
	constexpr std::uint32_t kLutEntries = 5;
	// The disk phase LUT's 12 floats (DiskPhaseFrame), at the latch's start.
	constexpr std::uint32_t kDiskPhaseBytes = 12 * sizeof(float);
	// LutGen's push block: the shared handles, three SRVs, the output and three samplers. The sky view adds the sun's transmittance.
	constexpr std::uint32_t kLutGenWords = 4 + 3 + 1 + 3;
	constexpr std::uint32_t kDiskPhaseWords = 1 + 2;

	constexpr std::string_view IdOf(Lut a_lut)
	{
		switch (a_lut) {
		case Lut::Transmittance:
			return PhysicalSkyPasses::kTransmittanceLutId;
		case Lut::Multiscatter:
			return PhysicalSkyPasses::kMultiscatterLutId;
		case Lut::SkyView:
			return PhysicalSkyPasses::kSkyViewLutId;
		case Lut::AerialPerspective:
			return PhysicalSkyPasses::kApLutId;
		case Lut::DiskPhase:
			return PhysicalSkyPasses::kDiskPhaseLutId;
		case Lut::DirLightTransmittance:
			return PhysicalSkyPasses::kDirLightTransmittanceId;
		default:
			return {};
		}
	}

	/** @brief The 2D LUTs by Lut, empty for the 3D AP LUT. Declared with no dependencies: one version each. */
	std::array<RenderGraph::Frame::DeclaredTexture2D, kLutCount>& Twins2D()
	{
		static std::array<RenderGraph::Frame::DeclaredTexture2D, kLutCount> s_twins;
		return s_twins;
	}

	RenderGraph::Frame::DeclaredTexture3D& ApTwin()
	{
		static RenderGraph::Frame::DeclaredTexture3D s_twin;
		return s_twin;
	}

	/** @brief The AP shadow, declared on the render size. History: the next frame's reflection faces read it. */
	RenderGraph::Frame::DeclaredTexture2D& ApShadowTwin()
	{
		static RenderGraph::Frame::DeclaredTexture2D s_twin;
		return s_twin;
	}

	/** @brief The sky tail, the sky-view LUT's fixed shape. History: the next frame's reflection faces read it. */
	RenderGraph::Frame::DeclaredTexture2D& SkyTailTwin()
	{
		static RenderGraph::Frame::DeclaredTexture2D s_twin;
		return s_twin;
	}

	const GraphResources::Resource* TwinOf(Lut a_lut)
	{
		if (a_lut == Lut::AerialPerspective)
			return ApTwin().Get();
		return Twins2D()[static_cast<std::size_t>(a_lut)].Get();
	}

	// The next frame's reflection faces read them, before that frame writes them.
	GraphResources::Options LutOptions(Lut a_lut)
	{
		GraphResources::Options options{ .lifetime = a_lut == Lut::DiskPhase ? GraphResources::Lifetime::Persistent : GraphResources::Lifetime::History,
			.birth = RenderGraph::Frame::Birth::Zero() };
		// Lighting multiplies the sun by it, so before the first write it lets all light through.
		if (a_lut == Lut::DirLightTransmittance)
			options.birth = RenderGraph::Frame::Birth::Value({ 1.0f, 1.0f, 1.0f, 1.0f });
		return options;
	}

	/** @brief LutGen's group counts. */
	std::array<std::uint32_t, 3> LutGroups(Lut a_lut)
	{
		switch (a_lut) {
		case Lut::Transmittance:
			return { (PhysicalSky::kTrLutW + 7u) >> 3, (PhysicalSky::kTrLutH + 7u) >> 3, 1 };
		case Lut::Multiscatter:
			// Each group integrates sixteen directions for four LUT texels.
			return { (PhysicalSky::kMsLutW + 1u) >> 1, (PhysicalSky::kMsLutH + 1u) >> 1, 1 };
		case Lut::SkyView:
			return { (PhysicalSky::kSvLutW + 7u) >> 3, (PhysicalSky::kSvLutH + 7u) >> 3, 1 };
		case Lut::AerialPerspective:
			// Two rays per group; all depth intervals are evaluated in parallel.
			return { (PhysicalSky::kApLutW + 1u) >> 1, PhysicalSky::kApLutH, 1 };
		default:
			return { 1, 1, 1 };
		}
	}
}

struct PhysicalSkyPasses::Impl
{
	std::shared_ptr<RenderGraph::RunGate> gate;
	std::shared_ptr<org::LatchBlock> latch;
	// Queued at setup.
	std::array<RenderGraph::Programs::Fixed<ComputeProgram>, kLutGenEntries> lutPrograms;
	RenderGraph::Programs::Fixed<ComputeProgram> diskPhaseProgram;
	// The Sampler enumerators', kept as long as the programs.
	std::array<org::OwnedDescriptorBinding, 3> samplers;

	// Render thread. Set at the feature's EarlyPrepass, taken by the next commit.
	bool luts = false;
	std::array<float, 12> diskPhase{};
	// Only when their constants changed.
	RenderGraph::Frame::OneShot atmosphereShot{ "the sky's transmittance and multiscatter" };
	RenderGraph::Frame::OneShot diskPhaseShot{ "the sun disk's phase" };

	// The AP shadow (cs.physical-sky) and the AP composite (cs.physical-sky.composite). Empty programs mean neither is on the graph.
	RenderGraph::Programs::Fixed<ComputeProgram> shadowFull, shadowHalf, applyAp, skyTail;
	std::shared_ptr<RenderGraph::RunGate> prepassGate, compositeGate;
	std::shared_ptr<org::LatchBlock> prepassLatch;
	// For inputs a frame does not have.
	DCLF::NullTextures nulls{ PhysicalSkyPasses::kName };

	// The declared clients. The Prepass and composite keys add what the last Prepass found, which is not a variable yet:
	// a change is an event, and the next revision registers the client for it.
	RenderGraph::Frame::DeclaredClient lutClient;
	// Each registration keeps the inputs it was made from. The composite's commit reads the adopted one's (Adopted()).
	RenderGraph::Frame::DeclaredClientOf<const ShadowInputs> prepassClient;
	RenderGraph::Frame::DeclaredClientOf<const CompositeInputs> compositeClient;
	RenderGraph::Frame::Observed<ShadowSeen> shadowObserved{ "PhysicalSky.ApShadow" };
	RenderGraph::Frame::Observed<CompositeInputs> compositeObserved{ "PhysicalSky.Composite" };
	std::string inputNote;                  // the last missing AP shadow input, logged when it changes
	std::uint64_t beganFrame = UINT64_MAX;  // the render frame (FrameClock) BeginFrame last ran for

	// Render thread. Set at the feature's Prepass, taken by the next commit.
	std::optional<ShadowLatch> shadow;
	std::uint32_t shadowEntry = kShadowFullEntry;
	std::array<std::uint32_t, 2> shadowGroups{};
	std::uint64_t compositeFrame = UINT64_MAX;  // the render frame (FrameClock) StageComposite staged
	bool tail = false;                          // the sky tail

	void Commit()
	{
		if (std::exchange(luts, false)) {
			// Transmittance and multiscatter keep their last contents while the atmosphere constants stay the same.
			const bool atmosphere = atmosphereShot.Due();
			if (atmosphere)
				atmosphereShot.Take();
			const auto first = atmosphere ? 0u : static_cast<std::uint32_t>(Lut::SkyView);
			for (std::uint32_t i = first; i < kLutGenEntries; ++i) {
				const auto groups = LutGroups(static_cast<Lut>(i));
				gate->OpenDispatch(i, groups[0], groups[1], groups[2]);
			}
		}
		if (diskPhaseShot.Due()) {
			latch->Write(RenderGraph::RunGate::Current(), 0, std::as_bytes(std::span(diskPhase)));
			gate->OpenDispatch(kDiskPhaseEntry, (PhysicalSky::kDiskPhaseLutSize + 63u) / 64u, 3, 1);
			diskPhaseShot.Take();
		}
	}

	void CommitPrepass()
	{
		if (std::exchange(tail, false))
			prepassGate->OpenDispatch(kSkyTailEntry, (PhysicalSky::kSvLutW + 7u) >> 3, (PhysicalSky::kSvLutH + 7u) >> 3, 1);
		if (!shadow)
			return;
		prepassLatch->WriteValue(RenderGraph::RunGate::Current(), 0, *shadow);
		prepassGate->OpenDispatch(shadowEntry, shadowGroups[0], shadowGroups[1], 1);
		shadow.reset();
	}

	/** @brief Opens the AP composite only when the graph composite writes kMAIN this frame, into the target the pass declares. */
	void CommitComposite()
	{
		const auto held = compositeClient.Adopted();
		if (compositeFrame != RenderGraph::FrameClock::BeginFrame() || !held)
			return;
		const auto frame = DeferredComposite::Get().GraphComposite();
		// Interiors get no aerial perspective, though the sky may be forced on there.
		if (!frame || frame->interior || frame->main != held->main)
			return;
		// A composite whose schedule does not hold it yet writes nothing this frame.
		if (!FrameAnchors::Place(kDeferredClientId, FrameAnchors::Anchor::DeferredComposite).draws)
			return;
		const auto groups = Util::RenderDispatchCount();
		compositeGate->OpenDispatch(VolumetricCloudsPasses::WrittenSlot(), groups.x, groups.y, 1);
	}

	/** @brief The LUT client's registration. It has no dependencies, so it is made once, at the first revision. */
	bool MakeLutClient(FrameAnchors::ClientDesc& a_client, const std::shared_ptr<Impl>& a_self)
	{
		namespace AnchorPasses = RenderGraph::AnchorPasses;
		using Bind = AnchorPasses::Bind;
		const auto& tr = *TwinOf(Lut::Transmittance);
		const auto& ms = *TwinOf(Lut::Multiscatter);
		const auto& diskPhaseLut = *TwinOf(Lut::DiskPhase);
		const std::array samplerBinds{ Bind::Handle(samplers[0].Index()), Bind::Handle(samplers[1].Index()), Bind::Handle(samplers[2].Index()) };
		// Before IBL's and other EarlyPrepass clients, which read nothing of these.
		AnchorPasses::Builder builder(FrameAnchors::Anchor::EarlyPrepass, kLutsClientId, -20, latch, gate);
		builder.Add(AnchorPasses::Dispatch{ .name = "disk-phase",
			.program = diskPhaseProgram.Get(),
			.bindings = { Bind::Uav(diskPhaseLut), Bind::Latch(0) },
			.gate = kDiskPhaseEntry });
		constexpr std::array<const char*, kLutGenEntries> names{ "transmittance", "multiscatter", "sky-view", "aerial-perspective" };
		for (std::uint32_t i = 0; i < kLutGenEntries; ++i) {
			const auto lut = static_cast<Lut>(i);
			// The transmittance LUT reads none, the multiscatter LUT only the transmittance one.
			const bool readsTr = lut != Lut::Transmittance;
			const bool readsMs = lut == Lut::SkyView || lut == Lut::AerialPerspective;
			std::vector<Bind> bindings{ Bind::Shared(), readsTr ? Bind::Srv(tr) : Bind::Unused(), readsMs ? Bind::Srv(ms) : Bind::Unused(),
				readsMs ? Bind::Srv(diskPhaseLut) : Bind::Unused(), Bind::Uav(*TwinOf(lut)) };
			bindings.insert(bindings.end(), samplerBinds.begin(), samplerBinds.end());
			if (lut == Lut::SkyView)
				bindings.push_back(Bind::Uav(*TwinOf(Lut::DirLightTransmittance)));
			builder.Add(AnchorPasses::Dispatch{ .name = names[i], .program = lutPrograms[i].Get(), .bindings = std::move(bindings), .gate = i });
		}
		a_client.id = kLutsClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("Physical Sky");
		a_client.gates = { gate };
		a_client.registerResources = [](org::RenderGraph& a_graph) {
			for (std::size_t i = 0; i < kLutCount; ++i)
				TwinOf(static_cast<Lut>(i))->Register(a_graph);
		};
		// Every run closes the gate first, so a frame without the feature dispatches nothing.
		a_client.active = [state = a_self] { return state->luts || state->diskPhaseShot.Due(); };
		a_client.commit = [state = a_self](const FrameAnchors::Point&) { state->Commit(); };
		logger::info("[ORG] Physical Sky: the LUTs run on the render graph at the EarlyPrepass anchor ({})", kLutsClientId);
		return true;
	}

	/** @brief The Prepass client's registration for a key, when a revision starts. */
	bool MakePrepass(const ShadowInputs& a_inputs, FrameAnchors::ClientDesc& a_client, const std::shared_ptr<Impl>& a_self)
	{
		namespace AnchorPasses = RenderGraph::AnchorPasses;
		using Bind = AnchorPasses::Bind;
		const auto depth = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY));
		if (!depth) {
			logger::error("[ORG] Physical Sky: the depth copy cannot be imported for the AP shadow");
			return false;
		}
		const auto& output = *ApShadowTwin();
		using Null = DCLF::NullTextures::Kind;
		const auto null = [this](Null a_kind) { return Bind::Handle(nulls(a_kind)); };
		// In ShadowAccum's resource list order.
		const std::vector<Bind> bindings{ Bind::Shared(), Bind::Srv(depth), a_inputs.shadowMap ? Bind::SrvArray(a_inputs.shadowMap) : null(Null::Texture2DArray), Bind::Latch(0),
			a_inputs.terrain.empty() ? null(Null::Texture2D) : Bind::Published(a_inputs.terrain),
			a_inputs.cloud.empty() ? null(Null::TextureCube) : Bind::Published(a_inputs.cloud, static_cast<std::uint32_t>(org::SRVViewType::TextureCube)),
			a_inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kShadowVolumeId) : null(Null::Texture3D), Bind::Uav(output), Bind::Handle(samplers[0].Index()) };
		AnchorPasses::Builder builder(FrameAnchors::Anchor::Prepass, kPrepassClientId, kPrepassOrder, prepassLatch, prepassGate);
		// Every version is born zero (no shadow), for readers on frames no AP shadow ran.
		builder.Add(AnchorPasses::Dispatch{ .name = "ap-shadow", .program = shadowFull.Get(), .bindings = bindings, .gate = kShadowFullEntry });
		builder.Add(AnchorPasses::Dispatch{ .name = "ap-shadow.half", .program = shadowHalf.Get(), .bindings = bindings, .gate = kShadowHalfEntry });
		// The sky tail, in LutGen's list order. The LUTs are read by id, after the pre-depth stage wrote them. The cloud diffuse
		// transport is the second row of ViewAtmosphere's reflection sky SH, by id. The shader reads it only with the clouds on. It
		// is born zero and cleared when the reflection medium stops, which reads as no transport.
		const bool transport = a_inputs.transport && ViewAtmosphereReflection::Get().TransportPublished();
		const auto& tailOutput = *SkyTailTwin();
		builder.Add(AnchorPasses::Dispatch{ .name = "sky-tail",
			.program = skyTail.Get(),
			.bindings = { Bind::Shared(), Bind::Published(PhysicalSkyPasses::kTransmittanceLutId), Bind::Published(PhysicalSkyPasses::kMultiscatterLutId),
				Bind::Published(PhysicalSkyPasses::kDiskPhaseLutId), Bind::Uav(tailOutput), Bind::Handle(samplers[0].Index()), Bind::Handle(samplers[1].Index()),
				Bind::Handle(samplers[2].Index()), a_inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kShadowVolumeId) : null(Null::Texture3D),
				a_inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kCloudShadowMeanId) : null(Null::Texture2D),
				transport ? Bind::Published(ViewAtmosphereReflection::kSkySHId) : null(Null::Texture2D) },
			.gate = kSkyTailEntry });
		a_client.id = kPrepassClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("Physical Sky");
		a_client.gates = { prepassGate };
		a_client.registerResources = [](org::RenderGraph& a_graph) {
			ApShadowTwin()->Register(a_graph);
			SkyTailTwin()->Register(a_graph);
		};
		a_client.active = [state = a_self] { return state->shadow.has_value() || state->tail; };
		a_client.commit = [state = a_self](const FrameAnchors::Point&) { state->CommitPrepass(); };
		// Every registration commits the same run, so the one the schedule holds keeps running until a newer one is adopted (by id).
		logger::info("[ORG] Physical Sky: an AP shadow for the next revision ({}; shadow map {}, terrain heights {}, cloud layer {}, clouds {})", kPrepassClientId,
			a_inputs.shadowMap ? "imported" : "none", a_inputs.terrain.empty() ? "none" : a_inputs.terrain, a_inputs.cloud.empty() ? "none" : a_inputs.cloud,
			a_inputs.clouds);
		return true;
	}

	/** @brief The composite client's registration for a key, when a revision starts. */
	bool MakeComposite(const CompositeInputs& a_inputs, FrameAnchors::ClientDesc& a_client, const std::shared_ptr<Impl>& a_self)
	{
		namespace AnchorPasses = RenderGraph::AnchorPasses;
		using Bind = AnchorPasses::Bind;
		const auto main = FrameAnchors::EngineTexture(FrameAnchors::Colour(a_inputs.main));
		const auto depth = a_inputs.depth ? FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY)) : FrameAnchors::Texture{};
		if (!main || (a_inputs.depth && !depth)) {
			logger::error("[ORG] Physical Sky: the main target {} or the depth copy cannot be imported for the aerial perspective", a_inputs.main);
			return false;
		}
		const auto null = Bind::Handle(nulls(DCLF::NullTextures::Kind::Texture2D));
		const auto srvOr = [&](const FrameAnchors::Texture& a_texture) { return a_texture ? Bind::Srv(a_texture) : null; };
		// In ApplyAerialPerspectiveCS's resource list order. A null depth reads zero.
		const auto bindings = [&](std::string_view a_tr, std::string_view a_lum) {
			return std::vector<Bind>{ Bind::Shared(), Bind::Uav(main), srvOr(depth), Bind::Published(PhysicalSkyPasses::kApLutId),
				Bind::Published(PhysicalSkyPasses::kApShadowId), a_inputs.clouds ? Bind::Published(a_tr) : null,
				a_inputs.clouds ? Bind::Published(a_lum) : null,
				a_inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kLightningChannelsId) : null, Bind::Handle(samplers[1].Index()) };
		};
		AnchorPasses::Builder builder(FrameAnchors::Anchor::DeferredComposite, kCompositeClientId, kCompositeOrder, {}, compositeGate);
		builder.Add(AnchorPasses::Dispatch{ .name = "apply", .program = applyAp.Get(), .bindings = bindings(VolumetricCloudsPasses::kVolTrCurrentId, VolumetricCloudsPasses::kVolLumCurrentId), .gate = 0 });
		// The clouds write two sets of targets in turn.
		builder.Add(AnchorPasses::Dispatch{ .name = "apply.1", .program = applyAp.Get(), .bindings = bindings(VolumetricCloudsPasses::kVolTrCurrent1Id, VolumetricCloudsPasses::kVolLumCurrent1Id), .gate = 1 });
		a_client.id = kCompositeClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("Physical Sky");
		a_client.gates = { compositeGate };
		a_client.active = [state = a_self] { return state->compositeFrame == RenderGraph::FrameClock::BeginFrame(); };
		a_client.commit = [state = a_self](const FrameAnchors::Point&) { state->CommitComposite(); };
		logger::info("[ORG] Physical Sky: an aerial perspective after the graph composite for the next revision ({}; main target {}, depth {}, clouds {})",
			kCompositeClientId, a_inputs.main, a_inputs.depth ? "the depth copy" : "none (no Dynamic Cubemaps)", a_inputs.clouds ? "the graph's" : "none");
		return true;
	}

	/** @brief The three clients, declared at Setup. */
	void DeclareClients(const std::shared_ptr<Impl>& a_self)
	{
		using namespace RenderGraph::Frame;
		const std::weak_ptr<Impl> weak = a_self;
		const auto& settings = globals::features::physicalSky.settings;
		lutClient = DeclareClient<bool>(
			kLutsClientId, Dependencies{}, [](const Inputs&) -> std::optional<bool> { return true; },
			[weak](const bool&, FrameAnchors::ClientDesc& a_client) {
				const auto state = weak.lock();
				return state && state->MakeLutClient(a_client, state);
			},
			// A new registration has not written the cached LUTs yet.
			[](const bool&) { globals::features::physicalSky.atmosphereLutCache.Invalidate(); });
		if (!shadowFull || !applyAp)
			return;
		// While the sky is on, with what the last Prepass found.
		prepassClient = DeclareClient<ShadowInputs, const ShadowInputs>(
			kPrepassClientId, DependsOn(settings.enabled, globals::features::viewAtmosphere.settings.enabled, shadowObserved.Var()),
			[weak](const Inputs& a_in) -> std::optional<ShadowInputs> {
				const auto state = weak.lock();
				if (!state || !a_in.Get(globals::features::physicalSky.settings.enabled))
					return std::nullopt;
				const auto* seen = state->shadowObserved.Get(a_in);
				if (!seen)
					return std::nullopt;
				auto inputs = seen->Resolved();
				// The medium clears its transport only at a reflection face, and there may be none for long after it is switched off.
				const auto& atmosphere = globals::features::viewAtmosphere;
				inputs.transport = inputs.clouds && atmosphere.loaded && a_in.Get(atmosphere.settings.enabled) != 0;
				return inputs;
			},
			[weak](const ShadowInputs& a_inputs, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const ShadowInputs> {
				const auto state = weak.lock();
				if (!state || !state->MakePrepass(a_inputs, a_client, state))
					return nullptr;
				return std::make_shared<const ShadowInputs>(a_inputs);
			});
		// The clouds' screen targets are one texel while the clouds are off, so the composite reads them only with the clouds on in
		// the same revision. Dynamic Cubemaps is loaded or not for the session.
		compositeClient = DeclareClient<CompositeInputs, const CompositeInputs>(
			kCompositeClientId, DependsOn(settings.enabled, settings.enableVolumetricClouds, compositeObserved.Var()),
			[weak](const Inputs& a_in) -> std::optional<CompositeInputs> {
				const auto state = weak.lock();
				const auto& sky = globals::features::physicalSky.settings;
				if (!state || !a_in.Get(sky.enabled))
					return std::nullopt;
				const auto* seen = state->compositeObserved.Get(a_in);
				if (!seen)
					return std::nullopt;
				auto inputs = *seen;
				inputs.depth = globals::features::dynamicCubemaps.loaded;
				inputs.clouds = inputs.clouds && a_in.Get(sky.enableVolumetricClouds);
				return inputs;
			},
			[weak](const CompositeInputs& a_inputs, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const CompositeInputs> {
				const auto state = weak.lock();
				if (!state || !state->MakeComposite(a_inputs, a_client, state))
					return nullptr;
				return std::make_shared<const CompositeInputs>(a_inputs);
			});
	}
};

PhysicalSkyPasses::PhysicalSkyPasses() = default;
PhysicalSkyPasses::~PhysicalSkyPasses() = default;

bool PhysicalSkyPasses::FrameValue(const CS::Setting<bool>& a_setting)
{
	return a_setting.Adopted();
}

void PhysicalSkyPasses::MakeTextures(const D3D11_TEXTURE2D_DESC& a_main)
{
	// Once a session. The textures are published, so they are never torn down.
	if (ApShadowTwin())
		return;
	using namespace RenderGraph::Frame;
	// The LUTs and the sky tail have fixed shapes: declared with no dependencies, so each has one version for the session.
	const auto fixed2D = [](std::string_view a_id, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format, const GraphResources::Options& a_options) {
		const D3D11_TEXTURE2D_DESC desc{ .Width = a_width, .Height = a_height, .MipLevels = 1, .ArraySize = 1, .Format = a_format, .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
		auto declared = DeclareTexture2D(std::string(a_id), Dependencies{}, [desc](const Inputs&) { return desc; }, a_options);
		PublishedResources::Publish(a_id, *declared);
		return declared;
	};
	const auto lut2D = [&](Lut a_lut, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format = DXGI_FORMAT_R16G16B16A16_FLOAT) {
		Twins2D()[static_cast<std::size_t>(a_lut)] = fixed2D(IdOf(a_lut), a_width, a_height, a_format, LutOptions(a_lut));
	};
	lut2D(Lut::Transmittance, PhysicalSky::kTrLutW, PhysicalSky::kTrLutH);
	lut2D(Lut::DirLightTransmittance, 1, 1);
	lut2D(Lut::Multiscatter, PhysicalSky::kMsLutW, PhysicalSky::kMsLutH);
	lut2D(Lut::SkyView, PhysicalSky::kSvLutW, PhysicalSky::kSvLutH);
	lut2D(Lut::DiskPhase, PhysicalSky::kDiskPhaseLutSize, 3, DXGI_FORMAT_R32G32B32A32_FLOAT);
	const D3D11_TEXTURE3D_DESC apDesc{ .Width = PhysicalSky::kApLutW, .Height = PhysicalSky::kApLutH, .Depth = PhysicalSky::kApLutD, .MipLevels = 1, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
	ApTwin() = DeclareTexture3D(std::string(kApLutId), Dependencies{}, [apDesc](const Inputs&) { return apDesc; }, LutOptions(Lut::AerialPerspective));
	PublishedResources::Publish(kApLutId, *ApTwin());

	// The next frame's reflection faces read the sky tail and the AP shadow too.
	const GraphResources::Options history{ .lifetime = GraphResources::Lifetime::History, .birth = Birth::Zero() };
	SkyTailTwin() = fixed2D(kSkyTailId, PhysicalSky::kSvLutW, PhysicalSky::kSvLutH, DXGI_FORMAT_R16G16B16A16_FLOAT, history);
	// Sized for the render: the pass covers the dynamic-resolution region, and readers load it by pixel.
	// Every version is born zero, which is no shadow, so nothing in the frame clears a new one.
	auto shadowDesc = a_main;
	shadowDesc.Format = DXGI_FORMAT_R8_UNORM;
	shadowDesc.MipLevels = 1;
	shadowDesc.Usage = D3D11_USAGE_DEFAULT;
	shadowDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	shadowDesc.CPUAccessFlags = shadowDesc.MiscFlags = 0;
	ApShadowTwin() = DeclareTexture2D(std::string(kApShadowId), RenderSized(shadowDesc), history);
	PublishedResources::Publish(kApShadowId, *ApShadowTwin());
}

void PhysicalSkyPasses::Setup()
{
	// Once a session. The LUTs are published, so they are never torn down.
	if (!BeginSetup())
		return;
	auto next = std::make_shared<Impl>();
	for (std::uint32_t i = 0; i < kLutGenEntries; ++i) {
		const auto value = std::to_wstring(i);
		next->lutPrograms[i] = RenderGraph::Programs::Queue("PhysicalSky", ComputeProgram::Desc{ .source = kLutShader, .constantWords = kLutGenWords + (static_cast<Lut>(i) == Lut::SkyView ? 1u : 0u), .defines = { { L"LUTGEN", value } } });
	}
	next->diskPhaseProgram = RenderGraph::Programs::Queue("PhysicalSky", ComputeProgram::Desc{ .source = kDiskPhaseShader, .constantWords = kDiskPhaseWords });
	// The sky view repeats around the horizon.
	auto skyView = ShaderBindings::SamplerDescOf(ShaderBindings::SamplerPreset::LinearClamp);
	skyView.addressU = rhi::AddressMode::Wrap;
	next->samplers = { ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp), ShaderBindings::CreateSampler(skyView),
		ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearWrap) };
	next->gate = RenderGraph::RunGate::Create("cs.physical-sky.luts.gate", kLutEntries);
	next->latch = RenderGraph::MakeLatch("cs.physical-sky.luts.latch", kDiskPhaseBytes);
	const bool samplers = std::ranges::all_of(next->samplers, [](const auto& a_sampler) { return static_cast<bool>(a_sampler); });
	if (!samplers)
		Fatal("the LUT samplers could not be made");

	// The AP shadow, the sky tail and the AP composite.
	next->shadowFull = RenderGraph::Programs::Queue("PhysicalSky", ComputeProgram::Desc{ .source = kShadowAccumShader, .constantWords = kShadowAccumWords });
	next->shadowHalf = RenderGraph::Programs::Queue("PhysicalSky",
		ComputeProgram::Desc{ .source = kShadowAccumShader, .constantWords = kShadowAccumWords, .defines = { { L"HALF_RES", L"" } } });
	next->applyAp = RenderGraph::Programs::Queue("PhysicalSky", ComputeProgram::Desc{ .source = kApplyApShader, .constantWords = kApplyApWords });
	next->skyTail = RenderGraph::Programs::Queue("PhysicalSky",
		ComputeProgram::Desc{ .source = kLutShader, .constantWords = kSkyTailWords, .defines = { { L"LUTGEN", L"2" }, { L"SKY_TAIL", L"" } } });
	next->prepassGate = RenderGraph::RunGate::Create("cs.physical-sky.gate", kPrepassEntries);
	next->compositeGate = RenderGraph::RunGate::Create("cs.physical-sky.composite.gate", 2);
	next->prepassLatch = RenderGraph::MakeLatch("cs.physical-sky.latch", static_cast<std::uint32_t>(sizeof(ShadowLatch)));
	impl = next;
	// Every client follows the frame revisions from the first one on.
	next->DeclareClients(next);
}

void PhysicalSkyPasses::BeginFrame(PhysicalSky& a_feature)
{
	if (!IsActive() || impl->beganFrame == RenderGraph::FrameClock::BeginFrame())
		return;
	impl->beganFrame = RenderGraph::FrameClock::BeginFrame();
	VolumetricCloudsPasses::Get().FollowVersions(a_feature);
	// Reset ran before the Begin that adopted the newest revision. An off switch in it applies to this frame already, since
	// its clients and textures went with it. An on switch waits for the next Reset.
	if (!a_feature.IsActive())
		a_feature.cbData = {};
	else if (!a_feature.VolumetricCloudsEnabled() || !VolumetricCloudsPasses::OutputsWritten())
		// Before the clouds' first run, draws read zero views in place of their outputs. Zero transmittance is a black sky, so the
		// shaders are told there are no clouds yet.
		a_feature.cbData.enableVolumetricClouds = 0;
	// The adopted revision may have brought the placed clouds new maps.
	a_feature.BindCloudPlacement();
	if (a_feature.cbData.enabled)
		a_feature.SetCloudAltitudes();
}

std::uint32_t PhysicalSkyPasses::SamplerIndex(Sampler a_sampler, std::shared_ptr<const void>* a_owner) const
{
	const auto at = static_cast<std::size_t>(a_sampler);
	if (!IsActive() || at >= impl->samplers.size() || !impl->samplers[at])
		return kNoSampler;
	if (a_owner)
		*a_owner = impl->samplers[at].Owner();
	return impl->samplers[at].Index();
}

void PhysicalSkyPasses::GenerateLuts(PhysicalSky& a_feature)
{
	// A run of the client takes them. Before the first revision holds it the LUTs are not written, which is before the world.
	if (!IsActive())
		return;
	impl->luts = true;
	if (a_feature.atmosphereLutCache.Update(PhysicalSkyLut::MakeAtmosphereLutKey(a_feature.cbData)))
		impl->atmosphereShot.Request();
	// Only when the constants change.
	const auto parameters = a_feature.DiskPhaseParameters();
	if (!a_feature.diskPhaseValid || parameters != a_feature.diskPhaseParameters) {
		impl->diskPhase = parameters;
		impl->diskPhaseShot.Request();
		a_feature.diskPhaseParameters = parameters;
		a_feature.diskPhaseValid = true;
	}
}

void PhysicalSkyPasses::AccumShadow(const PhysicalSky& a_feature)
{
	if (!IsActive() || !impl->shadowFull)
		return;
	auto& state = *impl;
	state.shadow.reset();
	const auto note = [&](const std::string& a_missing) {
		if (state.inputNote != a_missing) {
			if (!a_missing.empty())
				logger::warn("[ORG] Physical Sky: the AP shadow reads no {}: it is not on the render graph", a_missing);
			state.inputNote = a_missing;
		}
	};

	ShadowSeen seen;
	auto& inputs = seen.inputs;
	ShadowLatch latch{};
	if (!globals::state->isMapMenuOpen) {
		const auto shadow = Deferred::LatchDirectionalShadow();
		latch.light = shadow.light;
		latch.lightCount = shadow.lit ? 1u : 0u;
		// The key imports it: an engine depth target's slot, or the view as its own.
		seen.shadowMap = RenderGraph::DepthViewSource::Of(shadow.map);
		std::string missing;
		if (globals::features::terrainShadows.IsShadowMapReady())
			inputs.terrain = TerrainShadowsPasses::kShadowHeightId;
		if (globals::features::cloudShadows.loaded) {
			inputs.cloud = CloudShadowsPasses::PublishedLayerId(CloudShadows::kMaxCloudLayers - 1);
			if (inputs.cloud.empty())
				missing = "Cloud Shadows layer";
		}
		note(missing);
		inputs.clouds = CloudsOnGraph(a_feature);
	} else {
		// The map menu has no shadows.
		latch.clear = 1;
		if (const auto* last = state.shadowObserved.Latest())
			seen = *last;
	}
	// What the AP shadow reads is not a variable yet. A change is an event: the next revision registers the client again.
	state.shadowObserved.Observe(seen);

	const bool half = a_feature.settings.halfResApShadow && !latch.clear;
	// The dynamic-resolution region, inside the bound version.
	const auto extent = RenderGraph::Frame::Revision::Adopted().Extent(ApShadowTwin());
	std::uint32_t width = (std::min)(static_cast<std::uint32_t>(a_feature.cbData.frameDim.x), extent[0]);
	std::uint32_t height = (std::min)(static_cast<std::uint32_t>(a_feature.cbData.frameDim.y), extent[1]);
	if (half) {
		width = (width + 1u) / 2u;
		height = (height + 1u) / 2u;
	}
	state.shadowEntry = half ? kShadowHalfEntry : kShadowFullEntry;
	state.shadowGroups = { (width + 7u) >> 3, (height + 7u) >> 3 };
	// A run of the registration the frame holds takes it. Before the first one is adopted, nothing does.
	state.shadow = latch;
}

void PhysicalSkyPasses::GenerateSkyTail(const PhysicalSky& a_feature)
{
	if (!IsActive() || !impl->skyTail)
		return;
	auto& state = *impl;
	// The tail shares the AP shadow's client, whose other inputs it keeps. The clouds are the tail's own input too, and no AP shadow
	// runs to note them while ViewAtmosphere's medium replaces it.
	const auto* last = state.shadowObserved.Latest();
	ShadowSeen seen = last ? *last : ShadowSeen{};
	seen.inputs.clouds = CloudsOnGraph(a_feature);
	state.shadowObserved.Observe(seen);
	state.tail = true;
}

void PhysicalSkyPasses::StageComposite(const PhysicalSky& a_feature)
{
	if (!IsActive() || !impl->applyAp)
		return;
	auto& state = *impl;
	// SetFrame of this frame comes later, so this is the last frame's target. The commit checks this frame's.
	const auto frame = DeferredComposite::Get().GraphComposite();
	if (!frame)
		return;
	// ViewAtmosphere's medium replaces the aerial perspective (ViewAtmosphere::Enabled() in the shader), and this pass has no medium.
	if (globals::features::viewAtmosphere.IsPrepared())
		return;
	CompositeInputs inputs;
	inputs.main = frame->main;
	// Whether the composite binds the depth copy is the key's: Dynamic Cubemaps is loaded or not for the session.
	inputs.clouds = CloudsOnGraph(a_feature);
	// Not frame variables: a change is an event, and the next revision registers the client again.
	state.compositeObserved.Observe(inputs);
	state.compositeFrame = RenderGraph::FrameClock::BeginFrame();
}
