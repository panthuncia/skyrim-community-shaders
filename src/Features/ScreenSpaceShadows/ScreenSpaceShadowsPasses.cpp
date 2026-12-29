#include "ScreenSpaceShadowsPasses.h"
#include "RenderGraph/Fatal.h"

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
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Utils/Game.h"
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
#	include "RenderGraph/ProgramBuild.h"
#endif

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

	struct Program
	{
		std::shared_ptr<const ComputeProgram> compute;
		std::uint32_t sampleCount = 0;
	};

	using Defines = std::vector<std::pair<std::wstring, std::wstring>>;

	/**
	* @brief Render thread, at setup. Every sample count's defines, SAMPLE_COUNT's value set per build. They
	* are marked to take the common defines at each build.
	*/
	Defines ResolveDefines()
	{
		Defines defines{ { L"SAMPLE_COUNT", L"0" } };
		// The depth texture's HLSL type follows Terrain Blending.
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ L"TERRAIN_BLENDING", L"" });
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
		return RenderGraph::ProgramBuild::WithCommonDefines(defines, L"cs_6_6");
#else
		return defines;
#endif
	}

	/** @brief Any thread. Null, logged, on failure. */
	std::shared_ptr<const Program> LoadProgram(rhi::Device a_device, std::uint32_t a_sampleCount, Defines a_defines)
	{
		for (auto& [name, value] : a_defines)
			if (name == L"SAMPLE_COUNT")
				value = std::to_wstring(a_sampleCount);
		auto program = std::make_shared<Program>();
		program->sampleCount = a_sampleCount;
		program->compute = ComputeProgram::Load(a_device,
			{ .source = "ScreenSpaceShadows/RaymarchCS.hlsl", .constantWords = ShaderBindings::Words<RaymarchBlock>(), .defines = std::move(a_defines), .commonDefines = false });
		return program->compute ? program : nullptr;
	}

	/** @brief The sample count a revision's values give: the multiplier at the revision's render size. */
	std::uint32_t SampleCountFor(const RenderGraph::Frame::Inputs& a_in)
	{
		const auto render = a_in.Get(RenderGraph::Frame::Vars::RenderSize());
		return ScreenSpaceShadows::ScaleSampleCount(a_in.Get(globals::features::screenSpaceShadows.bendSettings.SampleCount),
			float2{ static_cast<float>(render.width), static_cast<float>(render.height) });
	}

	/** @brief The z-prepass copy's slot, stable for the session. */
	FrameAnchors::Texture PrepassCopy()
	{
		return FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY));
	}

	/** @brief What the client is made for. A disabled feature keeps the clear, since readers Load t45 by pixel. */
	struct Shape
	{
		std::shared_ptr<const Program> program;  // null while disabled: no raymarch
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
				.program = a_shape.program->compute,
				.bindings = { a_shape.depth.resource ? Bind::Srv(a_shape.depth.resource) : Bind::Published(a_shape.depth.published), Bind::Uav(*a_fixed->output),
					Bind::Handle(a_fixed->sampler.Index()), Bind::Constants(0, sizeof(RaymarchEntry)) },
				.gate = 0,
				.steps = kMaxDispatches });
		a_client.passes = builder.TakeOrFatal(ScreenSpaceShadowsPasses::kName);
		a_client.registerResources = [a_fixed](org::RenderGraph& a_graph) { a_fixed->output->Register(a_graph); };
		a_client.gates = { a_fixed->gate };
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
			a_shape.program ? fmt::format("{} samples", a_shape.program->sampleCount) : std::string("off, clear only"), DepthLabel(a_shape.depth));
		return true;
	}
}

namespace ScreenSpaceShadowsDetail
{
	DepthSource DepthFor(const RenderGraph::Frame::Inputs& a_in)
	{
		// Terrain Blending publishes its blended depth at setup, for the session.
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
	// Declared at Setup and kept. A new sample count is a program built off the render thread, a new shape a new client.
	RenderGraph::Frame::DeclaredProgram<Program> program;
	RenderGraph::Frame::DeclaredClient client;
};

ScreenSpaceShadowsPasses::ScreenSpaceShadowsPasses() = default;
ScreenSpaceShadowsPasses::~ScreenSpaceShadowsPasses() = default;

void ScreenSpaceShadowsPasses::Setup(const D3D11_TEXTURE2D_DESC& a_desc)
{
	auto* host = BeginSetup();
	if (!host)
		return;
	using namespace RenderGraph::Frame;
	const auto& bend = globals::features::screenSpaceShadows.bendSettings;
	const auto& terrainEnabled = globals::features::terrainBlending.settings.Enabled;
	auto fixed = std::make_shared<Fixed>();
	// Point, border white, since beyond the screen is far depth with no shadow.
	fixed->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointBorderWhite);
	// Published, so never aliased. Declared on the render size: readers Load it by pixel, and Bend's dispatches write only inside the render size. A new size is a new version, adopted with a frame
	// revision, with no graph build.
	fixed->output = DeclareTexture2D(std::string(kShadowTextureId), RenderSized(a_desc),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
	fixed->latch = RenderGraph::MakeLatch("cs.screen-space-shadows.latch", static_cast<std::uint32_t>(sizeof(RaymarchLatchData)));
	// One entry per dispatch of Bend's list, plus the clear.
	fixed->gate = RenderGraph::RunGate::Create("cs.screen-space-shadows.dispatches", kMaxDispatches + 1);
	if (!PrepassCopy())
		Fatal("the z-prepass copy has no slot");
	auto made = std::make_unique<Impl>();
	// The sample count follows the multiplier and the render size. Its programs are built on the programs lane, before the
	// revision that needs them starts.
	made->program = DeclareProgram("ScreenSpaceShadows::Raymarch", DependsOn(Vars::RenderSize(), bend.SampleCount), [](const Inputs& a_in) { return SampleCountFor(a_in); }, [device = org::host::Device(*host), defines = ResolveDefines()](const std::uint32_t& a_sampleCount) { return LoadProgram(device, a_sampleCount, defines); });
	made->client = DeclareClient<Shape>(
		kClientId, DependsOn(bend.Enable, bend.SampleCount, Vars::RenderSize(), terrainEnabled, TerrainBlendingPasses::PagesVar()),
		[self = made.get()](const Inputs& a_in) -> std::optional<Shape> {
			Shape shape;
			if (a_in.Get(globals::features::screenSpaceShadows.bendSettings.Enable))
				shape.program = self->program.For(a_in);
			shape.depth = DepthFor(a_in);
			return shape;
		},
		[fixed](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return MakeClient(fixed, a_shape, a_client); });
	// DCLF's colour passes read it by name, ordered after the raymarch. Published once: readers follow its versions.
	PublishedResources::Publish(*fixed->output);
	impl = std::move(made);
	logger::info(
		"[ORG] Screen Space Shadows runs on the render graph ({}x{}, {} samples, depth from {}); its texture, program and client follow "
		"the frame revisions",
		a_desc.Width, a_desc.Height, SampleCountFor(Inputs(nullptr)),
		DepthLabel(DepthFor(Inputs(nullptr))));
}
