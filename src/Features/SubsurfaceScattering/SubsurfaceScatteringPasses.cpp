#include "SubsurfaceScatteringPasses.h"

#include "Deferred.h"
#include "RenderGraph/Fatal.h"

#include "Features/SubsurfaceScattering.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/VersionedTexture.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
	namespace Vars = RenderGraph::Frame::Vars;

	constexpr const char* kClientId = "cs.subsurface";
	constexpr const char* kExtractionShader = "SubsurfaceScattering/DiffuseExtractionCS.hlsl";
	constexpr const char* kBlurShader = "SubsurfaceScattering/SeparableSSSCS.hlsl";

	using ShaderBindings::Handle;

	// In DIFFUSE_EXTRACTION_RESOURCES order.
	struct ExtractionBlock
	{
		SharedConstants::Handles shared;
		Handle output, color, mask, albedo;
		Handle perFrame;
		std::uint32_t skinRect;
	};
	static_assert(sizeof(ExtractionBlock) == 40, "matches the shader's push block (check-dual-target-shaders reports 40 bytes)");

	// In SEPARABLE_SSS_RESOURCES order.
	struct BlurBlock
	{
		SharedConstants::Handles shared;
		Handle output, color, depth, mask, albedo, normal, pointSampler;
		Handle perFrame;
		std::uint32_t skinRect;
	};
	static_assert(sizeof(BlurBlock) == 52, "matches the shader's push block (check-dual-target-shaders reports 52 bytes)");

	// SSSConstants per run. Each skin rect's group counts are in a gate entry of its own, open only while the frame has that many.
	using LatchData = SubsurfaceScattering::BlurCB;
	static_assert(sizeof(LatchData) % 16 == 0);
	constexpr std::uint32_t kGateEntry = 0;  // the first rect's, open in every frame with skin in view
	constexpr std::uint32_t kSkinRects = static_cast<std::uint32_t>(SubsurfaceScattering::SkinRects::kMax);

	enum Mode : int
	{
		kSeparable = 0,
		kBurley = 1,
	};

	int ModeOf(int a_ssMode) { return a_ssMode == kBurley ? kBurley : kSeparable; }

	const char* ModeName(int a_mode) { return a_mode == kBurley ? "Burley" : "separable"; }

	using Program = std::shared_ptr<const ComputeProgram>;

	/**
	* @brief One mode's programs. Separable: the extraction, the horizontal and the vertical blur. Burley: its extraction and its
	* blur, with no second blur.
	*/
	struct ModePrograms
	{
		int mode = kSeparable;
		Program extraction, blur, secondBlur;
	};

	/** @brief Any thread. */
	template <class Block>
	Program LoadProgram(rhi::Device a_device, const char* a_source, const wchar_t* a_define = nullptr)
	{
		ComputeProgram::Desc desc{ .source = a_source, .constantWords = ShaderBindings::Words<Block>() };
		if (a_define)
			desc.defines.emplace_back(a_define, L"");
		return ComputeProgram::Load(a_device, desc);
	}

	/** @brief Any thread. Null, logged by ComputeProgram, on failure. */
	std::shared_ptr<const ModePrograms> LoadModePrograms(rhi::Device a_device, int a_mode)
	{
		const bool burley = a_mode == kBurley;
		ModePrograms programs{ .mode = a_mode,
			.extraction = LoadProgram<ExtractionBlock>(a_device, kExtractionShader, burley ? L"BURLEY" : nullptr),
			.blur = LoadProgram<BlurBlock>(a_device, kBlurShader, burley ? L"BURLEY" : L"HORIZONTAL") };
		if (!burley)
			programs.secondBlur = LoadProgram<BlurBlock>(a_device, kBlurShader);
		if (!programs.extraction || !programs.blur || (!burley && !programs.secondBlur))
			return nullptr;
		return std::make_shared<const ModePrograms>(std::move(programs));
	}

	/** @brief The engine targets the passes read. Slots, stable for the session, so a new version of one is not a change here. */
	struct Targets
	{
		FrameAnchors::Texture main, mask, albedo, normal, depth;

		explicit operator bool() const { return main && mask && albedo && normal && depth; }
	};

	Targets ImportTargets()
	{
		using namespace FrameAnchors;
		return { EngineTexture(Colour(RE::RENDER_TARGETS::kMAIN)), EngineTexture(Colour(MASKS)), EngineTexture(Colour(ALBEDO)),
			EngineTexture(Colour(NORMALROUGHNESS)), EngineTexture(Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY)) };
	}

	/**
	* @brief Made at setup and kept. The working textures are versioned transients: they keep their descriptor slots over a size
	* change where the driver needs that (OpenRenderGraph/DriverWorkarounds.h). blurTemp is one texel for Burley.
	*/
	struct Fixed
	{
		RenderGraph::Frame::DeclaredTexture2D diffuseNoAlbedo, blurTemp;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding pointSampler;
		Targets targets;
	};

	/** @brief What a registration is made for: the mode's programs and the render size. */
	struct Shape
	{
		std::shared_ptr<const ModePrograms> programs;
		Vars::Extent2D extent{};

		bool operator==(const Shape&) const = default;
	};

	/** @brief The registration for a new shape, when a revision starts. Only the shape's mode has passes. */
	void MakeClient(const std::shared_ptr<const Fixed>& a_fixed, const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		a_client.id = kClientId;
		a_client.sharedConstants = true;
		a_client.gates = { a_fixed->gate };
		const int mode = a_shape.programs->mode;
		// Both are written and read in this run only, so they can share memory. The passes write only the frame's
		// skin rects of them, which hold every pixel a later pass reads (SubsurfaceScattering::FrameSkinRects). The rects do not
		// overlap and a blur reads only inside its own, so each pass runs them side by side.
		const auto diffuse = RenderGraph::AnchorPasses::TextureOf(*a_fixed->diffuseNoAlbedo);
		const auto temp = RenderGraph::AnchorPasses::TextureOf(*a_fixed->blurTemp);
		// After SSGI's passes, below 200, and before the composite. Every pass waits on the gate entry, so
		// the anchor can run in a frame phase.
		using namespace RenderGraph::AnchorPasses;
		const auto& targets = a_fixed->targets;
		Builder builder(FrameAnchors::Anchor::DeferredPasses, kClientId, mode == kBurley ? 199 : 200, a_fixed->latch, a_fixed->gate);
		if (mode == kBurley) {
			// Burley's extraction writes only masked pixels. The clear defines the others, so the texture never
			// shows what its aliased memory held.
			builder.Add(ClearOf("clear", *a_fixed->diffuseNoAlbedo, {}, kGateEntry));
		}
		// The main target without albedo, into the albedo-free copy.
		builder.Add(Dispatch{ .name = "extract",
			.program = a_shape.programs->extraction,
			.bindings = { Bind::Shared(), Bind::Uav(diffuse), Bind::Srv(targets.main), Bind::Srv(targets.mask), Bind::Srv(targets.albedo), Bind::Constants(0), Bind::Step() },
			.gate = kGateEntry,
			.steps = kSkinRects });
		// Horizontal into the temporary, vertical into the main target, or Burley's from the albedo-free copy into the main target.
		const auto blur = [&](const char* a_name, const Program& a_program, const FrameAnchors::Texture& a_color, const FrameAnchors::Texture& a_output) {
			builder.Add(Dispatch{ .name = a_name,
				.program = a_program,
				.bindings = { Bind::Shared(), Bind::Uav(a_output), Bind::Srv(a_color), Bind::Srv(targets.depth), Bind::Srv(targets.mask), Bind::Srv(targets.albedo),
					Bind::Srv(targets.normal), Bind::Handle(a_fixed->pointSampler.Index()), Bind::Constants(0), Bind::Step() },
				.gate = kGateEntry,
				.steps = kSkinRects });
		};
		if (mode == kBurley) {
			blur("burley", a_shape.programs->blur, diffuse, targets.main);
		} else {
			blur("horizontal", a_shape.programs->blur, diffuse, temp);
			blur("vertical", a_shape.programs->secondBlur, temp, targets.main);
		}
		a_client.passes = builder.TakeOrFatal(SubsurfaceScatteringPasses::kName);
		a_client.registerResources = [a_fixed](org::RenderGraph& a_graph) {
			a_fixed->diffuseNoAlbedo->Register(a_graph);
			a_fixed->blurTemp->Register(a_graph);
		};
		a_client.commit = [a_fixed, mode](const FrameAnchors::Point&) {
			auto& feature = globals::features::subsurfaceScattering;
			const auto skin = feature.FrameSkinRects(mode);
			auto constants = feature.BuildBlurConstants(mode);
			for (std::uint32_t i = 0; i < skin.count; ++i) {
				const auto& rect = skin.rects[i];
				std::ranges::copy(std::array{ rect.left, rect.top, rect.right, rect.bottom }, constants.SkinRects[i]);
				a_fixed->gate->OpenDispatch(kGateEntry + i, (rect.Width() + 7) / 8, (rect.Height() + 7) / 8, 1);
			}
			a_fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, constants);
		};
		logger::info("[ORG] Subsurface Scattering: a client for the next revision ({} blur, working textures {}x{}{})", ModeName(mode), a_shape.extent.width,
			a_shape.extent.height, a_fixed->diffuseNoAlbedo->FramePlaceable() ? "" : ", kept apart");
	}
}

struct SubsurfaceScatteringPasses::Impl
{
	RenderGraph::Frame::DeclaredClient client;
};

SubsurfaceScatteringPasses::SubsurfaceScatteringPasses() = default;
SubsurfaceScatteringPasses::~SubsurfaceScatteringPasses() = default;

void SubsurfaceScatteringPasses::Setup(const D3D11_TEXTURE2D_DESC& a_desc)
{
	auto* host = BeginSetup();
	if (!host)
		return;
	try {
		using namespace RenderGraph::Frame;
		const auto& ssMode = globals::features::subsurfaceScattering.settings.SSMode;
		const auto modeIn = [&ssMode](const Inputs& a_in) { return ModeOf(a_in.Get(ssMode)); };
		auto fixed = std::make_shared<Fixed>();
		fixed->pointSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointClamp);
		// Both hold what the world drew, and the shaders read them by pixel or at UVs over the render size. Both are Transient, so they
		// may share memory with others.
		const GraphResources::Options transient{ .lifetime = GraphResources::Lifetime::Transient };
		fixed->diffuseNoAlbedo = DeclareTexture2D("SSS::DiffuseNoAlbedo", RenderSized(a_desc), transient);
		fixed->blurTemp = DeclareTexture2D("SSS::BlurHorizontalTemp", RenderSized(a_desc), transient,
			ExistsWhen(DependsOn(ssMode), [modeIn](const Inputs& a_in) { return modeIn(a_in) != kBurley; }));
		fixed->latch = RenderGraph::MakeLatch("cs.subsurface.latch", static_cast<std::uint32_t>(sizeof(LatchData)));
		fixed->gate = RenderGraph::RunGate::Create("cs.subsurface.dispatch", kSkinRects);
		// The engine's targets are declared before any feature's setup, so a missing slot is an error.
		const auto targets = ImportTargets();
		if (!targets)
			Fatal(fmt::format("an engine target has no slot (main {}, masks {}, albedo {}, normals {}, depth {})", static_cast<bool>(targets.main),
				static_cast<bool>(targets.mask), static_cast<bool>(targets.albedo), static_cast<bool>(targets.normal), static_cast<bool>(targets.depth)));
		fixed->targets = targets;
		// Built on the programs lane, before the revision that needs them starts.
		const auto programs = DeclareProgram("SubsurfaceScattering::Programs", DependsOn(ssMode), modeIn,
			[device = org::host::Device(*host)](const int& a_mode) { return LoadModePrograms(device, a_mode); });
		impl = std::make_unique<Impl>();
		// Registered at setup's build, so the first frame has it. A new render size registers the client again.
		impl->client = DeclareClient<Shape>(
			kClientId, DependsOn(ssMode, Vars::RenderSize()),
			[programs](const Inputs& a_in) -> std::optional<Shape> { return Shape{ programs.For(a_in), a_in.Get(Vars::RenderSize()) }; },
			[fixed](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) {
				MakeClient(fixed, a_shape, a_client);
				return true;
			});
		logger::info("[ORG] Subsurface Scattering runs on the render graph ({}x{}, {} blur); its programs, client and working textures follow the frame revisions",
			a_desc.Width, a_desc.Height, ModeName(ModeOf(Inputs(nullptr).Get(ssMode))));
	} catch (const std::exception& e) {
		Fatal(fmt::format("setup threw: {}", e.what()));
	}
}
