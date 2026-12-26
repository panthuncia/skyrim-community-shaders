// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/TerrainBlending/TerrainBlendingPasses.h"
#include "Snapshot/EngineReads.h"

TerrainBlendingPasses::TerrainBlendingPasses() = default;
TerrainBlendingPasses::~TerrainBlendingPasses() = default;

#include "Features/TerrainBlending.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Utils/Logging.h"

#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <array>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.terrain-blending";
	constexpr const char* kShader = "TerrainBlending/DepthBlend.hlsl";
	constexpr const char* kClearClientId = "cs.terrain-blending.terrain-depth-clear";
	// DepthBlend.hlsl's numthreads.
	constexpr std::uint32_t kGroupSize = 8;

	// DepthBlend.hlsl's resources, in list order.
	struct DepthBlendBlock
	{
		ShaderBindings::Handle blendedDepth, blendedDepth16, mask, mainDepth, terrainDepth;
	};
}

struct TerrainBlendingPasses::Impl
{
	RenderGraph::Programs::Fixed<ComputeProgram> program;
	// Declared at Setup on the main depth's size (Vars::WorldSize). A new size is a new version, adopted with a frame revision.
	RenderGraph::Frame::DeclaredTexture2D blendedDepth;
	RenderGraph::Frame::DeclaredTexture2D blendedDepth16;
	RenderGraph::Frame::DeclaredTexture2D mask;
	// Registered whatever Enabled is. Its key imports the depth textures the last depth pass, or setup's build point, found.
	RenderGraph::Frame::DeclaredClient client;
	// The terrain depth's slot, noted once the main depth exists too. Zero before that, so no client is made for a depth that is
	// not there. Neither slot changes afterwards: a new size is a new version.
	RenderGraph::Frame::Observed<std::uintptr_t> observedTerrainDepth{ "TerrainBlending.TerrainDepth" };
	// Why a frame blended nothing, each reason logged once.
	Util::ReasonLog lagReasons{ "[ORG] Terrain Blending" };

	/** @brief In publish order. */
	std::array<std::pair<std::string_view, GraphResources::Texture2D*>, 3> Outputs() const
	{
		return { { { kBlendedDepthId, blendedDepth.Get() }, { kBlendedDepth16Id, blendedDepth16.Get() }, { kMaskId, mask.Get() } } };
	}
};

namespace
{
	using Impl = TerrainBlendingPasses::Impl;
	using RenderGraph::AnchorPasses::Bind;

	/** @brief Whether objects fade into the terrain pages. A static, since other features' declarations depend on it whatever is set up first. */
	RenderGraph::Frame::Observed<bool>& PagesDraw()
	{
		static RenderGraph::Frame::Observed<bool> s_pages{ "TerrainBlending.TerrainPages" };
		return s_pages;
	}

	/** @brief Call before the depth table points its SRV at the blended depth. */
	FrameAnchors::Texture MainDepth()
	{
		return FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN));
	}

	/** @brief The terrain depth, for the session. */
	RenderGraph::Frame::DeclaredTexture2D& TerrainDepthTwin()
	{
		static RenderGraph::Frame::DeclaredTexture2D s_twin;
		return s_twin;
	}

	struct DepthClearFrame
	{
		std::uint32_t width = 0, height = 0;
		rhi::Format format = rhi::Format::Unknown;
		// Recorded at execution, so a run that left it closed skips.
		std::shared_ptr<const RenderGraph::RunGate> gate;
	};

	struct DepthClearBindings
	{
		org::DeclaredViewToken depth;
	};

	/** @brief Clears to 1 and keeps stencil. */
	class TerrainDepthClearPass final : public org::TypedRenderGraphPass<TerrainDepthClearPass, DepthClearFrame, DepthClearBindings>
	{
	public:
		TerrainDepthClearPass(FrameAnchors::Texture a_depth, rhi::Format a_format, std::shared_ptr<const RenderGraph::RunGate> a_gate) :
			depth(std::move(a_depth)), format(a_format), gate(std::move(a_gate)) {}

		DepthClearBindings Declare(org::PassBuilder& a_builder) { return { a_builder.DepthReadWrite(depth).View() }; }

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, depth.Key(), gate.get()); }

		// The size of the version the preparation binds, which a kept recording checks itself.
		DepthClearFrame Prepare(const DepthClearBindings&, const org::PassPrepareContext& a_context) const
		{
			const auto size = depth.PreparedSize(a_context);
			return { size.width, size.height, format, gate };
		}

		// A kept late batch keeps its list while SkipsAtExecution's answer holds.
		static constexpr bool kRecordKeyedBySkip = true;
		// A late recording worker may record it: Record reads only its run, bindings and frame data.
		static constexpr bool kRecordOnWorker = true;

		// A run that left the gate closed records only barriers.
		static bool SkipsAtExecution(const DepthClearBindings&, const DepthClearFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return a_frame.gate && !a_frame.gate->IsOpen(a_recording.Run(), 0);
		}

		static void Record(const DepthClearBindings& a_bindings, const DepthClearFrame& a_frame, org::PassRecordContext& a_recording)
		{
			rhi::DepthAttachment attachment{};
			attachment.dsv = a_recording.View(a_bindings.depth);
			attachment.resource = a_recording.Resolve(a_bindings.depth).GetHandle();
			attachment.depthLoad = rhi::LoadOp::Clear;
			attachment.depthStore = rhi::StoreOp::Store;
			attachment.stencilLoad = rhi::LoadOp::Load;
			attachment.stencilStore = rhi::StoreOp::Store;
			attachment.clear.type = rhi::ClearValueType::DepthStencil;
			attachment.clear.format = a_frame.format;
			attachment.clear.depthStencil = { 1.0f, 0 };
			rhi::PassBeginInfo begin{};
			begin.depth = &attachment;
			begin.width = a_frame.width;
			begin.height = a_frame.height;
			begin.debugName = "TerrainBlending::ClearDepth";
			auto& commands = a_recording.Commands();
			commands.BeginPass(begin);
			commands.EndPass();
		}

	private:
		FrameAnchors::Texture depth;
		rhi::Format format;
		std::shared_ptr<const RenderGraph::RunGate> gate;
	};

	/** @brief The terrain depth's clear. Kept for the session, as the twin is. */
	RenderGraph::Frame::DeclaredClient& TerrainDepthClear()
	{
		static RenderGraph::Frame::DeclaredClient s_client;
		return s_client;
	}

	/** @brief The clear's registration, for the session. Its gate opens in the frames that blend, which draw terrain depth. */
	bool MakeTerrainDepthClear(FrameAnchors::ClientDesc& a_client, const FrameAnchors::Texture& a_depth)
	{
		std::shared_ptr<RenderGraph::RunGate> gate = RenderGraph::RunGate::Create(kClearClientId, 1);
		a_client.id = kClearClientId;
		a_client.passes.push_back({ .name = kClearClientId,
			.anchor = FrameAnchors::Anchor::EarlyPrepass,
			.order = -100,
			.kind = FrameAnchors::PassKind::Render,
			.make = [a_depth, format = a_depth.Format(), gate]() -> std::shared_ptr<org::RenderPass> {
				return std::make_shared<TerrainDepthClearPass>(a_depth, format, gate);
			},
			.atExecution = true });
		a_client.gates = { gate };
		a_client.commit = [gate](const FrameAnchors::Point&) {
			// The depth pass, later in this frame, takes the same adopted values.
			const bool* pages = PagesDraw().Adopted();
			if (globals::features::terrainBlending.FrameEnabled() && !(pages && *pages))
				gate->OpenDispatch(0, 1);
		};
		return true;
	}

	/**
	* @brief Right before Main::RenderDepth. The clear is registered for the session, whatever Enabled is: a switch of Enabled then
	* never leaves a frame without it.
	*/
	bool DeclareTerrainDepthClear(FrameAnchors::Texture a_depth)
	{
		using namespace RenderGraph::Frame;
		TerrainDepthClear() = DeclareClient<bool>(
			kClearClientId, DependsOn(),
			[](const Inputs&) -> std::optional<bool> { return true; },
			[a_depth = std::move(a_depth)](const bool&, FrameAnchors::ClientDesc& a_client) {
				return MakeTerrainDepthClear(a_client, a_depth);
			});
		return static_cast<bool>(TerrainDepthClear());
	}

	/** @brief What the blend's client is made for: its depth inputs, imported at the depth pass. */
	struct BlendInputs
	{
		FrameAnchors::Texture mainDepth;
		FrameAnchors::Texture terrainDepth;

		bool operator==(const BlendInputs& a_other) const { return mainDepth == a_other.mainDepth && terrainDepth == a_other.terrainDepth; }
	};

	/** @brief The blend's registration for a_inputs, when a revision starts. */
	bool MakeBlendClient(const std::shared_ptr<Impl>& a_impl, const BlendInputs& a_inputs, FrameAnchors::ClientDesc& a_client)
	{
		// Gated so the anchor can run in a frame phase.
		std::shared_ptr<RenderGraph::RunGate> gate = RenderGraph::RunGate::Create(kClientId, 1);
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::DepthDone, kClientId, 0, {}, gate);
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "depth-blend",
			.program = a_impl->program.Get(),
			.bindings = { Bind::Uav(*a_impl->blendedDepth), Bind::Uav(*a_impl->blendedDepth16), Bind::Uav(*a_impl->mask), Bind::Srv(a_inputs.mainDepth),
				Bind::Srv(a_inputs.terrainDepth) },
			.gate = 0u });
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal("Terrain Blending");
		a_client.registerResources = [current = a_impl](org::RenderGraph& a_graph) {
			for (const auto& [id, texture] : current->Outputs())
				texture->Register(a_graph);
		};
		a_client.gates = { gate };
		// One dispatch over the bound version. DepthBlend skips threads past the edge, and pixels outside a dynamic-resolution
		// viewport are never read. The counts are per run, so a new size needs no new registration.
		a_client.commit = [gate, current = a_impl](const FrameAnchors::Point&) {
			const auto extent = RenderGraph::Frame::Revision::Adopted().Extent(current->blendedDepth);
			gate->OpenDispatch(0, Util::DivideRoundUp(extent[0], kGroupSize), Util::DivideRoundUp(extent[1], kGroupSize), 1);
		};
		logger::info("[ORG] Terrain Blending: the depth blend's client for the next revision");
		return true;
	}

	D3D11_TEXTURE2D_DESC OutputDesc(UINT a_width, UINT a_height, DXGI_FORMAT a_format)
	{
		return { .Width = a_width,
			.Height = a_height,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
	}
}

void TerrainBlendingPasses::MakeTerrainDepth(const D3D11_TEXTURE2D_DESC& a_desc)
{
	auto& twin = TerrainDepthTwin();
	if (twin)
		return;
	if (!RenderGraphRuntime::Get().IsActive())
		Fatal("the render graph is not available for the terrain depth");
	D3D11_TEXTURE2D_DESC desc = a_desc;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	desc.MiscFlags = 0;
	// The main depth's size (Vars::WorldSize): the blend reads both at the same texels, and the near terrain draws use the main
	// depth's render area. A new size is a new version of both in one revision.
	using namespace RenderGraph::Frame;
	auto texture = DeclareTexture2D(std::string(kTerrainDepthId), DependsOn(Vars::DisplaySize(), Vars::RenderSize()), [desc](const Inputs& a_in) {
			const auto size = Vars::WorldSize(a_in);
			auto sized = desc;
			sized.Width = size.width;
			sized.Height = size.height;
			return sized; }, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
	if (!texture || !*texture || !texture->Versioned())
		Fatal(fmt::format("the terrain depth could not be made on the render graph (format {})", static_cast<int>(a_desc.Format)));
	// Published so every graph that declares it gets one resource.
	PublishedResources::Publish(kTerrainDepthId, *texture);
	if (!DeclareTerrainDepthClear(RenderGraph::AnchorPasses::TextureOf(*texture)))
		Fatal("the terrain depth's clear could not be put on the EarlyPrepass anchor");
	twin = std::move(texture);
	logger::info("[ORG] Terrain Blending: the terrain depth is a graph texture ({}x{}) that follows the world's size, published as {}", twin->Desc().Width,
		twin->Desc().Height, kTerrainDepthId);
}

FrameAnchors::Texture TerrainBlendingPasses::TerrainDepthGraph() const
{
	const auto& twin = TerrainDepthTwin();
	return twin ? RenderGraph::AnchorPasses::TextureOf(*twin) : FrameAnchors::Texture();
}

bool TerrainBlendingPasses::Holds() const
{
	return IsActive() && frame != FrameBlend::None;
}

ID3D11ShaderResourceView* TerrainBlendingPasses::BlendedDepthSRV(bool a_16bit) const
{
	if (!Holds())
		return nullptr;
	return a_16bit ? impl->blendedDepth16->SRV() : impl->blendedDepth->SRV();
}

void TerrainBlendingPasses::Setup()
{
	if (!BeginSetup())
		return;
	auto next = std::make_shared<Impl>();
	next->program = RenderGraph::Programs::Queue("TerrainBlending",
		ComputeProgram::Desc{ .source = kShader, .constantWords = ShaderBindings::Words<DepthBlendBlock>() });
	using namespace RenderGraph::Frame;
	// Declared on the world's size (Vars::WorldSize): a new size is a new version that readers follow without a graph build. The
	// engine target set writes it before this. The depth table names the blended depths through their exports.
	const auto declare = [&](std::string_view a_id, DXGI_FORMAT a_format, GraphResources::Export a_export) {
		return DeclareTexture2D(std::string(a_id), DependsOn(Vars::DisplaySize(), Vars::RenderSize()), [a_format](const Inputs& a_in) {
				const auto size = Vars::WorldSize(a_in);
				return OutputDesc(size.width, size.height, a_format); }, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = a_export });
	};
	next->blendedDepth = declare(kBlendedDepthId, DXGI_FORMAT_R32_FLOAT, GraphResources::Export::SRV);
	next->blendedDepth16 = declare(kBlendedDepth16Id, DXGI_FORMAT_R16_UNORM, GraphResources::Export::SRV);
	next->mask = declare(kMaskId, DXGI_FORMAT_R32_FLOAT, GraphResources::Export::None);
	for (const auto& [id, texture] : next->Outputs()) {
		if (!texture || !*texture || !texture->Versioned())
			Fatal("its textures could not be created");
	}
	// Published once, for the session. Readers are ordered after the blend and follow the versions.
	for (const auto& [id, texture] : next->Outputs())
		PublishedResources::Publish(id, *texture);
	// The client follows the observed inputs, whatever Enabled is, so a switch of Enabled never leaves a frame without it. Only a
	// frame with the adopted Enabled on runs the anchor. Setup's build point observes the inputs, so the setup build holds it.
	const std::weak_ptr<Impl> weak = next;
	next->client = DeclareClient<BlendInputs>(
		kClientId, DependsOn(globals::features::terrainBlending.settings.Enabled, next->observedTerrainDepth.Var()),
		[weak](const Inputs& a_in) -> std::optional<BlendInputs> {
			const auto current = weak.lock();
			if (!current)
				return std::nullopt;
			const auto* terrainDepth = current->observedTerrainDepth.Get(a_in);
			if (!terrainDepth || !*terrainDepth)
				return std::nullopt;
			BlendInputs inputs{ MainDepth(), Get().TerrainDepthGraph() };
			if (!inputs.mainDepth || !inputs.terrainDepth)
				Fatal("the main or terrain depth cannot be imported into the render graph");
			return inputs;
		},
		[weak](const BlendInputs& a_inputs, FrameAnchors::ClientDesc& a_client) {
			const auto current = weak.lock();
			return current && MakeBlendClient(current, a_inputs, a_client);
		});
	// Before the setup build: the engine's depth and the terrain depth exist by then.
	RenderGraph::Frame::Revision::OnSetupBuildPoint([] { Get().ObserveAtSetup(); });
	impl = std::move(next);
	logger::info("[ORG] Terrain Blending: the depth blend runs on the render graph; its textures and client follow the frame revisions");
}

void TerrainBlendingPasses::ObserveAtSetup()
{
	if (!IsActive())
		return;
	const void* mainDepth = CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture;
	if (!mainDepth || !TerrainDepthTwin()) {
		logger::warn("[ORG] Terrain Blending: the main or the terrain depth is missing at setup; the first depth pass observes them");
		return;
	}
	Observe();
}

void TerrainBlendingPasses::Observe()
{
	if (!IsActive())
		return;
	const void* mainDepth = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture;
	const auto terrainDepth = TerrainDepthGraph();
	if (!mainDepth || !terrainDepth)
		Fatal("the main or the terrain depth is missing");
	impl->observedTerrainDepth.Observe(reinterpret_cast<std::uintptr_t>(terrainDepth.Key()));
}

bool TerrainBlendingPasses::AdoptPages(bool a_active)
{
	PagesDraw().Observe(a_active);
	const bool* adopted = PagesDraw().Adopted();
	return adopted && *adopted;
}

const CS::Setting<std::uint64_t>& TerrainBlendingPasses::PagesVar() { return PagesDraw().Var(); }

bool TerrainBlendingPasses::BlendsDepthIn(const RenderGraph::Frame::Inputs& a_in)
{
	const auto& terrainBlending = globals::features::terrainBlending;
	const bool* pages = PagesDraw().Get(a_in);
	return terrainBlending.loaded && a_in.Get(terrainBlending.settings.Enabled) && !(pages && *pages);
}

void TerrainBlendingPasses::BeforeDepth(bool a_blends)
{
	frame = FrameBlend::None;
	if (!a_blends || !IsActive())
		return;
	frame = FrameBlend::Planned;
	const auto place = FrameAnchors::Place(kClientId, FrameAnchors::Anchor::DepthDone);
	if (!place.draws) {
		// The client is registered from setup's build, so only a stage that runs an older schedule lags. One that never will is fatal.
		if (!place.MayLag())
			Fatal(fmt::format("the depth stage will never hold the blend ({})", FrameAnchors::ReasonName(place.reason)));
		impl->lagReasons.Report(fmt::format("this frame blends nothing, and the blended depth keeps the last frame's ({})", FrameAnchors::ReasonName(place.reason)));
	}
}

void TerrainBlendingPasses::Blend()
{
	if (frame != FrameBlend::Planned)
		return;
	const auto ran = FrameAnchors::Run(FrameAnchors::Anchor::DepthDone);
	// Idle: the schedule lags (BeforeDepth logged it), so the blended depth keeps the last frame's. A failed run is fatal.
	if (ran.status == FrameAnchors::RunStatus::Failed || ran.status == FrameAnchors::RunStatus::Refused)
		Fatal(fmt::format("the DepthDone anchor did not run (status {})", static_cast<int>(ran.status)));
	frame = ran ? FrameBlend::Written : FrameBlend::Missed;
}
