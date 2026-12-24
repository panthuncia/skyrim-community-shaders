// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "ORGLocalContactShadows.h"

#include "Features/LightLimitFix.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/ScreenSpaceShadows/PrepassDepth.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainBlending/ORGTerrainBlending.h"
#include "Globals.h"
#include "Utils/Game.h"

#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"

#include <Render/LatchBlock.h>

#include <algorithm>
#include <optional>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.screen-space-shadows.local-contact";
	constexpr const char* kShader = "ScreenSpaceShadows/LocalContactCS.hlsl";
	// After the sun's raymarch, and so after the light culling and Terrain Blending's depth.
	constexpr std::int32_t kOrder = 110;

	enum Entry : std::uint32_t
	{
		kTrace,
		kBlur,
		kEntries,
	};

	// LOCAL_CONTACT_RESOURCES
	struct Block
	{
		ShaderBindings::Handle shared[4];
		ShaderBindings::Latch constants;
		ShaderBindings::Handle sceneDepth, traceTexture, output;
	};

	using RenderGraph::Frame::Inputs;
	using Extent = RenderGraph::Frame::DeclaredTransient2D::Extent;

	D3D11_TEXTURE2D_DESC StorageDesc(std::uint32_t a_width, std::uint32_t a_height)
	{
		return { .Width = a_width,
			.Height = a_height,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = DXGI_FORMAT_R16G16_FLOAT,
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
	}

	/** @brief Occlusion and view depth at 1/a_divisor of the render size, rounded up at each halving. */
	RenderGraph::Frame::SizedDesc2D SizeAt(std::uint32_t a_divisor)
	{
		using namespace RenderGraph::Frame;
		return { DependsOn(Vars::RenderSize()), [a_divisor](const Inputs& a_in) {
					const auto render = a_in.Get(Vars::RenderSize());
					const auto divided = [&](std::uint32_t a_size) { return std::max((a_size + a_divisor - 1) / a_divisor, 1u); };
					return StorageDesc(divided(render.width), divided(render.height));
				} };
	}

	bool Traced(const Inputs& a_in)
	{
		return globals::features::lightLimitFix.loaded && a_in.Get(globals::features::screenSpaceShadows.localContact.LocalContactEnable);
	}

	/** @brief What the client is made for. */
	struct Shape
	{
		ScreenSpaceShadowsDetail::DepthSource depth;
		Extent trace{};

		bool operator==(const Shape&) const = default;
	};

	/** @brief Made at setup and kept. */
	struct Fixed
	{
		RenderGraph::Programs::Fixed<ComputeProgram> trace, blur;
		RenderGraph::Frame::DeclaredTexture2D result;
		RenderGraph::Frame::DeclaredTransient2D traced;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
	};

	void Commit(const Fixed& a_fixed)
	{
		const auto size = Util::RenderSize();
		const std::uint32_t halfWidth = (static_cast<std::uint32_t>(size.x) + 1) / 2, halfHeight = (static_cast<std::uint32_t>(size.y) + 1) / 2;

		// Without a light in view the passes still write, so the result reads as unoccluded.
		auto& shadows = globals::features::screenSpaceShadows;
		ScreenSpaceShadows::LocalContactCB constants{};
		shadows.GatherContactLights(constants);
		constants.FullSize[0] = size.x;
		constants.FullSize[1] = size.y;
		constants.OutputSize[0] = static_cast<float>(halfWidth);
		constants.OutputSize[1] = static_cast<float>(halfHeight);
		constants.Strength = shadows.localContact.LocalContactStrength.Adopted();
		a_fixed.latch->WriteValue(RenderGraph::RunGate::Current(), 0, constants);

		const auto& gate = *a_fixed.gate;
		gate.OpenDispatch(kTrace, ((halfWidth + 1) / 2 + 7) / 8, ((halfHeight + 1) / 2 + 7) / 8);
		gate.OpenDispatch(kBlur, (halfWidth + 7) / 8, (halfHeight + 7) / 8);
	}

	/** @brief The registration for a new shape, when a revision starts. */
	bool MakeClient(const std::shared_ptr<const Fixed>& a_fixed, const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		using namespace RenderGraph::AnchorPasses;
		const std::shared_ptr<GraphResources::Texture2D> traced = a_fixed->traced.Make(a_shape.trace);
		const auto depth = a_shape.depth.resource ? Bind::Srv(a_shape.depth.resource) : Bind::Published(a_shape.depth.published);

		Builder builder(FrameAnchors::Anchor::Prepass, kClientId, kOrder, a_fixed->latch, a_fixed->gate);
		builder.Add(Dispatch{ .name = "trace",
			.program = a_fixed->trace.Get(),
			.bindings = { Bind::Shared(), Bind::Latch(0), depth, Bind::Unused(), Bind::Uav(*traced) },
			.gate = kTrace });
		builder.Add(Dispatch{ .name = "blur",
			.program = a_fixed->blur.Get(),
			.bindings = { Bind::Shared(), Bind::Latch(0), depth, Bind::Srv(*traced), Bind::Uav(*a_fixed->result) },
			.gate = kBlur });

		a_client.id = kClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal(ORGLocalContactShadows::kName);
		a_client.gates = { a_fixed->gate };
		a_client.registerResources = [a_fixed, traced](org::RenderGraph& a_graph) {
			a_fixed->result->Register(a_graph);
			RenderGraph::Frame::RegisterTransients(a_graph, { traced.get() });
		};
		a_client.commit = [a_fixed](const FrameAnchors::Point&) { Commit(*a_fixed); };
		logger::info("[ORG] Local contact shadows: a client for the next revision (traced at {}x{}, depth from {})", a_shape.trace[0], a_shape.trace[1],
			ScreenSpaceShadowsDetail::DepthLabel(a_shape.depth));
		return true;
	}
}

struct ORGLocalContactShadows::Impl
{
	std::shared_ptr<const Fixed> fixed;
	RenderGraph::Frame::DeclaredClient client;
};

ORGLocalContactShadows::ORGLocalContactShadows() = default;
ORGLocalContactShadows::~ORGLocalContactShadows() = default;

void ORGLocalContactShadows::Setup()
{
	if (!BeginSetup())
		return;
	using namespace RenderGraph::Frame;
	const auto& enable = globals::features::screenSpaceShadows.localContact.LocalContactEnable;
	auto fixed = std::make_shared<Fixed>();

	const auto queue = [](const wchar_t* a_define) {
		ComputeProgram::Desc desc{ .source = kShader, .entry = L"main", .constantWords = ShaderBindings::Words<Block>() };
		// As the D3D11 build, the depth texture's HLSL type follows Terrain Blending.
		if (globals::features::terrainBlending.loaded)
			desc.defines.emplace_back(L"TERRAIN_BLENDING", L"");
		if (a_define)
			desc.defines.emplace_back(a_define, L"");
		return RenderGraph::Programs::Queue("ScreenSpaceShadows", std::move(desc));
	};
	fixed->trace = queue(nullptr);
	fixed->blur = queue(L"BLUR");

	// Written whole every frame, but published, and only a texture that never shares memory can be.
	fixed->result = DeclareTexture2D(std::string(kTextureId), SizeAt(2),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = GraphResources::Export::None }, ExistsWhen(DependsOn(enable), &Traced));
	fixed->traced = DeclareTransient2D("ScreenSpaceShadows::LocalContactTrace", SizeAt(4), GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient });
	fixed->latch = RenderGraph::MakeLatch("cs.screen-space-shadows.local-contact.latch", static_cast<std::uint32_t>(sizeof(ScreenSpaceShadows::LocalContactCB)));
	fixed->gate = RenderGraph::RunGate::Create("cs.screen-space-shadows.local-contact.dispatches", kEntries);
	PublishedResources::Publish(*fixed->result);

	auto made = std::make_unique<Impl>();
	made->fixed = fixed;
	made->client = DeclareClient<Shape>(
		kClientId, DependsOn(enable, Vars::RenderSize(), globals::features::terrainBlending.settings.Enabled, ORGTerrainBlending::PagesVar()),
		[fixed](const Inputs& a_in) -> std::optional<Shape> {
			if (!Traced(a_in))
				return std::nullopt;
			Shape shape{ .depth = ScreenSpaceShadowsDetail::DepthFor(a_in), .trace = fixed->traced.ExtentAt(a_in) };
			if (!shape.depth)
				Fatal("the z-prepass copy has no slot");
			return shape;
		},
		[shared = std::shared_ptr<const Fixed>(fixed)](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return MakeClient(shared, a_shape, a_client); });
	impl = std::move(made);
}
