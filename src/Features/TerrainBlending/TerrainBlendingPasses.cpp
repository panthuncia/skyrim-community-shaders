
#include "Features/TerrainBlending/TerrainBlendingPasses.h"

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
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Utils/Logging.h"

#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <utility>

TerrainBlendingPasses::TerrainBlendingPasses() = default;
TerrainBlendingPasses::~TerrainBlendingPasses() = default;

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
	RenderGraph::Frame::DeclaredTexture2D terrainDepth, blendedDepth, blendedDepth16, mask;
	RenderGraph::Frame::DeclaredClient clearClient, client;
	// Why a frame blended nothing, each reason logged once.
	Util::ReasonLog lagReasons{ "[ORG] Terrain Blending" };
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
			return !a_frame.gate->IsOpen(a_recording.Run(), 0);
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

	/** @brief The clear's gate opens in the frames that blend, which draw terrain depth. */
	void MakeClearClient(const std::shared_ptr<Impl>& a_impl, FrameAnchors::ClientDesc& a_client)
	{
		const auto depth = RenderGraph::AnchorPasses::TextureOf(*a_impl->terrainDepth);
		const std::shared_ptr<RenderGraph::RunGate> gate = RenderGraph::RunGate::Create(kClearClientId, 1);
		a_client.id = kClearClientId;
		a_client.passes.push_back({ .name = kClearClientId,
			.anchor = FrameAnchors::Anchor::EarlyPrepass,
			.order = -100,
			.kind = FrameAnchors::PassKind::Render,
			.make = [depth, format = depth.Format(), gate]() -> std::shared_ptr<org::RenderPass> {
				return std::make_shared<TerrainDepthClearPass>(depth, format, gate);
			},
			.atExecution = true });
		a_client.gates = { gate };
		a_client.commit = [gate](const FrameAnchors::Point&) {
			// The depth pass, later in this frame, takes the same adopted values.
			const bool* pages = PagesDraw().Adopted();
			if (globals::features::terrainBlending.FrameEnabled() && !(pages && *pages))
				gate->OpenDispatch(0, 1);
		};
	}

	/** @brief At setup's build point, so before the depth table points its SRV at the blended depth. */
	void MakeBlendClient(const std::shared_ptr<Impl>& a_impl, FrameAnchors::ClientDesc& a_client)
	{
		const auto mainDepth = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN));
		if (!mainDepth)
			RenderGraph::Fatal(TerrainBlendingPasses::kName, "the main depth cannot be imported into the render graph");
		// Gated so the anchor can run in a frame phase.
		std::shared_ptr<RenderGraph::RunGate> gate = RenderGraph::RunGate::Create(kClientId, 1);
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::DepthDone, kClientId, 0, {}, gate);
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "depth-blend",
			.program = a_impl->program.Get(),
			.bindings = { Bind::Uav(*a_impl->blendedDepth), Bind::Uav(*a_impl->blendedDepth16), Bind::Uav(*a_impl->mask), Bind::Srv(mainDepth),
				Bind::Srv(*a_impl->terrainDepth) },
			.gate = 0u });
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal(TerrainBlendingPasses::kName);
		a_client.registerResources = [current = a_impl](org::RenderGraph& a_graph) {
			for (const auto* texture : { current->blendedDepth.Get(), current->blendedDepth16.Get(), current->mask.Get() })
				texture->Register(a_graph);
		};
		a_client.gates = { gate };
		// One dispatch over the bound version. DepthBlend skips threads past the edge, and pixels outside a dynamic-resolution
		// viewport are never read. The counts are per run, so a new size needs no new registration.
		a_client.commit = [gate, current = a_impl](const FrameAnchors::Point&) {
			const auto extent = RenderGraph::Frame::Revision::Adopted().Extent(current->blendedDepth);
			gate->OpenDispatch(0, Util::DivideRoundUp(extent[0], kGroupSize), Util::DivideRoundUp(extent[1], kGroupSize), 1);
		};
	}
}

FrameAnchors::Texture TerrainBlendingPasses::TerrainDepthGraph() const
{
	return IsActive() ? RenderGraph::AnchorPasses::TextureOf(*impl->terrainDepth) : FrameAnchors::Texture();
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

void TerrainBlendingPasses::Setup(const D3D11_TEXTURE2D_DESC& a_mainDepth)
{
	if (!BeginSetup())
		return;
	auto next = std::make_shared<Impl>();
	using namespace RenderGraph::Frame;
	// All have the main depth's size, since the blend reads both depths at the same texels, and the near terrain draws use the main
	// depth's render area. Readers follow a new size's versions without a graph build.
	const auto declare = [](std::string_view a_id, const D3D11_TEXTURE2D_DESC& a_desc, GraphResources::Export a_export = GraphResources::Export::None) {
		auto texture = DeclareTexture2D(std::string(a_id), RenderSized(a_desc), GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = a_export });
		PublishedResources::Publish(*texture);
		return texture;
	};
	D3D11_TEXTURE2D_DESC depth = a_mainDepth;
	depth.MipLevels = 1;
	depth.ArraySize = 1;
	depth.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	depth.MiscFlags = 0;
	next->terrainDepth = declare(kTerrainDepthId, depth);
	const auto output = [](DXGI_FORMAT a_format) {
		return D3D11_TEXTURE2D_DESC{ .MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
	};
	next->blendedDepth = declare(kBlendedDepthId, output(DXGI_FORMAT_R32_FLOAT), GraphResources::Export::SRV);
	next->blendedDepth16 = declare(kBlendedDepth16Id, output(DXGI_FORMAT_R16_UNORM), GraphResources::Export::SRV);
	next->mask = declare(kMaskId, output(DXGI_FORMAT_R32_FLOAT));
	next->program = RenderGraph::Programs::Queue("TerrainBlending",
		ComputeProgram::Desc{ .source = kShader, .constantWords = ShaderBindings::Words<DepthBlendBlock>() });

	// Both are registered whatever Enabled is, so a switch of it never leaves a frame without them.
	const auto client = [weak = std::weak_ptr(next)](const char* a_id, void (*a_make)(const std::shared_ptr<Impl>&, FrameAnchors::ClientDesc&)) {
		return DeclareClient<bool>(
			a_id, {}, [](const Inputs&) -> std::optional<bool> { return true; },
			[weak, a_make](const bool&, FrameAnchors::ClientDesc& a_client) {
				const auto state = weak.lock();
				if (state)
					a_make(state, a_client);
				return state != nullptr;
			});
	};
	next->clearClient = client(kClearClientId, &MakeClearClient);
	next->client = client(kClientId, &MakeBlendClient);
	impl = std::move(next);
	logger::info("[ORG] Terrain Blending: the terrain depth ({}x{}) and the depth blend run on the render graph and follow the world's size", impl->terrainDepth->Desc().Width,
		impl->terrainDepth->Desc().Height);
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
	frame = FrameBlend::Done;
}
