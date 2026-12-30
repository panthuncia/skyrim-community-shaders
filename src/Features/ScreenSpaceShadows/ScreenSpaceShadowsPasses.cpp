#include "ScreenSpaceShadowsPasses.h"
#include "RenderGraph/Fatal.h"

#include "Features/DrawcallLimitFix.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/ScreenSpaceShadows/PrepassDepth.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Utils/Game.h"

#include <Render/LatchBlock.h>

#include <array>
#include <optional>
#include <string>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.screen-space-shadows";
	constexpr std::uint32_t kMaxDispatches = ScreenSpaceShadows::Dispatches::kMax;
	// After the dispatches' entries. Every commit opens it.
	constexpr std::uint32_t kClearEntry = kMaxDispatches;

	using ScreenSpaceShadowsDetail::DepthFor;
	using ScreenSpaceShadowsDetail::DepthLabel;
	using ScreenSpaceShadowsDetail::DepthSource;

	// In RAYMARCH_RESOURCES order.
	struct RaymarchBlock
	{
		ShaderBindings::Handle depthTexture, outputTexture, pointBorderSampler, perFrame;
	};

	// A dispatch's RaymarchConstants, at the alignment its constant buffer view needs.
	struct alignas(org::ConstantViews::kAlignment) RaymarchEntry
	{
		ScreenSpaceShadows::RaymarchCB constants;
	};
	using RaymarchLatchData = std::array<RaymarchEntry, kMaxDispatches>;

	/** @brief The sample count a revision's values give: the multiplier at the revision's render size. */
	std::uint32_t SampleCountFor(const RenderGraph::Frame::Inputs& a_in)
	{
		const auto render = a_in.Get(RenderGraph::Frame::Vars::RenderSize());
		return ScreenSpaceShadows::ScaleSampleCount(a_in.Get(globals::features::screenSpaceShadows.bendSettings.SampleCount),
			float2{ static_cast<float>(render.width), static_cast<float>(render.height) });
	}

	FrameAnchors::Texture PrepassCopy()
	{
		return FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY));
	}

	/** @brief A disabled feature keeps the clear, since readers Load t45 by pixel. */
	struct Shape
	{
		std::shared_ptr<const ComputeProgram> program;  // null while disabled: no raymarch
		DepthSource depth;

		bool operator==(const Shape&) const = default;
	};

	/** @brief Made at setup and kept. */
	struct Fixed
	{
		RenderGraph::Frame::DeclaredTexture2D output;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding sampler;
	};

	/** @brief The registration for a new shape, when a revision starts. */
	bool MakeClient(const std::shared_ptr<const Fixed>& a_fixed, const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		using namespace RenderGraph::AnchorPasses;
		a_client.id = kClientId;
		Builder builder(FrameAnchors::Anchor::Prepass, kClientId, 100, a_fixed->latch, a_fixed->gate);
		builder.Add(ClearOf("clear", *a_fixed->output, { 1.0f, 1.0f, 1.0f, 1.0f }, kClearEntry));
		// Bend's dispatches write separate pixels, so they need no barrier between them.
		if (a_shape.program)
			builder.Add(Dispatch{ .name = "raymarch",
				.program = a_shape.program,
				.bindings = { a_shape.depth.resource ? Bind::Srv(a_shape.depth.resource) : Bind::Published(a_shape.depth.published), Bind::Uav(*a_fixed->output),
					Bind::Handle(a_fixed->sampler.Index()), Bind::Constants(0, sizeof(RaymarchEntry)) },
				.gate = 0,
				.steps = kMaxDispatches });
		a_client.passes = builder.TakeOrFatal(ScreenSpaceShadowsPasses::kName);
		a_client.registerResources = [a_fixed](org::RenderGraph& a_graph) { a_fixed->output->Register(a_graph); };
		const bool raymarch = static_cast<bool>(a_shape.program);
		a_client.commit = [a_fixed, raymarch](const FrameAnchors::Point&) {
			a_fixed->gate->OpenDispatch(kClearEntry, 1);
			if (!raymarch || !ScreenSpaceShadows::SunShadowsRead())
				return;
			// The output and the dispatches cover the render size.
			const auto dispatches = globals::features::screenSpaceShadows.BuildDispatches();
			RaymarchLatchData data{};
			for (std::uint32_t i = 0; i < dispatches.count; ++i)
				data[i].constants = dispatches.constants[i];
			a_fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, data);
			for (std::uint32_t i = 0; i < dispatches.count; ++i)
				a_fixed->gate->OpenDispatch(i, dispatches.groups[i][0], dispatches.groups[i][1], dispatches.groups[i][2]);
		};
		logger::info("[ORG] Screen Space Shadows: a client for the next revision ({}, depth from {})",
			raymarch ? "on" : "off, clear only", DepthLabel(a_shape.depth));
		return true;
	}
}

namespace ScreenSpaceShadowsDetail
{
	DepthSource DepthFor(const RenderGraph::Frame::Inputs& a_in)
	{
		if (TerrainBlendingPasses::BlendsDepthIn(a_in))
			return { nullptr, TerrainBlendingPasses::kBlendedDepthId };
		return { PrepassCopy(), {} };
	}

	const char* DepthLabel(const DepthSource& a_depth)
	{
		return a_depth.published.empty() ? "the z-prepass copy" : "Terrain Blending's graph texture";
	}
}

struct ScreenSpaceShadowsPasses::Impl
{
	RenderGraph::Frame::DeclaredProgram<ComputeProgram> program;
	RenderGraph::Frame::DeclaredClient client;
};

ScreenSpaceShadowsPasses::ScreenSpaceShadowsPasses() = default;
ScreenSpaceShadowsPasses::~ScreenSpaceShadowsPasses() = default;

void ScreenSpaceShadowsPasses::Setup()
try {
	if (!BeginSetup())
		return;
	using namespace RenderGraph::Frame;
	const auto& bend = globals::features::screenSpaceShadows.bendSettings;
	const auto& terrainEnabled = globals::features::terrainBlending.settings.Enabled;
	auto fixed = std::make_shared<Fixed>();
	// Point, border white, since beyond the screen is far depth with no shadow.
	fixed->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointBorderWhite);
	// Visibility for front faces, and the reversed depth offset's for back faces, which transmission reads.
	// Published, so never aliased. Readers Load it by pixel, and Bend's dispatches write only inside the render size.
	fixed->output = DeclareTexture2D(std::string(kShadowTextureId),
		RenderSized(CD3D11_TEXTURE2D_DESC(DXGI_FORMAT_R8G8_UNORM, 1, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
	fixed->latch = RenderGraph::MakeLatch("cs.screen-space-shadows.latch", static_cast<std::uint32_t>(sizeof(RaymarchLatchData)));
	fixed->gate = RenderGraph::RunGate::Create("cs.screen-space-shadows.dispatches", kMaxDispatches + 1);
	if (!PrepassCopy())
		Fatal("the z-prepass copy has no slot");
	auto made = std::make_unique<Impl>();
	// Built on the programs lane, before the revision that needs them starts.
	made->program = DeclareProgram(
		"ScreenSpaceShadows::Raymarch", DependsOn(Vars::RenderSize(), bend.SampleCount), [](const Inputs& a_in) { return SampleCountFor(a_in); },
		[terrainBlending = globals::features::terrainBlending.loaded](const std::uint32_t& a_sampleCount) {
			ComputeProgram::Desc desc{ .source = "ScreenSpaceShadows/RaymarchCS.hlsl",
				.constantWords = ShaderBindings::Words<RaymarchBlock>(),
				.defines = { { L"SAMPLE_COUNT", std::to_wstring(a_sampleCount) } } };
			// The depth texture's HLSL type follows Terrain Blending.
			if (terrainBlending)
				desc.defines.push_back({ L"TERRAIN_BLENDING", L"" });
			return RenderGraph::Programs::Load(desc);
		});
	made->client = DeclareClient<Shape>(
		kClientId, DependsOn(bend.Enable, bend.SampleCount, Vars::RenderSize(), terrainEnabled, DrawcallLimitFix::PipelineDependency()),
		[self = made.get()](const Inputs& a_in) -> std::optional<Shape> {
			Shape shape;
			if (a_in.Get(globals::features::screenSpaceShadows.bendSettings.Enable))
				shape.program = self->program.For(a_in);
			shape.depth = DepthFor(a_in);
			return shape;
		},
		[fixed](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return MakeClient(fixed, a_shape, a_client); });
	PublishedResources::Publish(*fixed->output);
	impl = std::move(made);
	logger::info(
		"[ORG] Screen Space Shadows runs on the render graph ({} samples, depth from {}); its texture, program and client follow "
		"the frame revisions",
		SampleCountFor(Inputs(nullptr)), DepthLabel(DepthFor(Inputs(nullptr))));
} catch (const std::exception& e) {
	Fatal(std::format("its setup threw ({})", e.what()));
}
