#include "ORGSubsurfaceScattering.h"

#include "RenderGraph/Fatal.h"
#include "Utils/Switches.h"

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Deferred.h"
#include "Features/SubsurfaceScattering.h"
#include "Globals.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "RenderGraph/AnchorPasses.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
#	include "RenderGraph/ProgramBuild.h"
#endif

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/VersionedTexture.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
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
	using Defines = std::vector<std::pair<std::wstring, std::wstring>>;

	/**
	* @brief One mode's programs. Separable: the extraction, the horizontal and the vertical blur. Burley: its extraction and its
	* blur, with no second blur.
	*/
	struct ModePrograms
	{
		int mode = kSeparable;
		Program extraction, blur, secondBlur;
	};

	/**
	* @brief Render thread, at setup. The defines every D3D11 build gets. They read State, so they are resolved here and not on
	* the programs lane. A program's own defines come first, as ComputeProgram::Load orders them, so the shader store hits.
	*/
	Defines ResolveCommonDefines()
	{
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
		return RenderGraph::ProgramBuild::WithCommonDefines({}, L"cs_6_6");
#else
		return {};
#endif
	}

	/**
	* @brief Any thread. a_own, then the common defines it does not name.
	*/
	template <class Block>
	Program LoadProgram(rhi::Device a_device, const char* a_source, Defines a_own, const Defines& a_common)
	{
		Defines defines = std::move(a_own);
		for (const auto& define : a_common)
			if (std::ranges::none_of(defines, [&](const auto& a_define) { return a_define.first == define.first; }))
				defines.push_back(define);
		return ComputeProgram::Load(a_device,
			{ .source = a_source, .constantWords = ShaderBindings::Words<Block>(), .defines = std::move(defines), .commonDefines = false });
	}

	/** @brief Any thread. Null, logged by ComputeProgram, on failure. */
	std::shared_ptr<const ModePrograms> LoadModePrograms(rhi::Device a_device, int a_mode, const Defines& a_common)
	{
		auto programs = std::make_shared<ModePrograms>();
		programs->mode = a_mode;
		if (a_mode == kBurley) {
			programs->extraction = LoadProgram<ExtractionBlock>(a_device, kExtractionShader, { { L"BURLEY", L"" } }, a_common);
			programs->blur = LoadProgram<BlurBlock>(a_device, kBlurShader, { { L"BURLEY", L"" } }, a_common);
			if (!programs->extraction || !programs->blur)
				return nullptr;
		} else {
			programs->extraction = LoadProgram<ExtractionBlock>(a_device, kExtractionShader, {}, a_common);
			programs->blur = LoadProgram<BlurBlock>(a_device, kBlurShader, { { L"HORIZONTAL", L"" } }, a_common);
			programs->secondBlur = LoadProgram<BlurBlock>(a_device, kBlurShader, {}, a_common);
			if (!programs->extraction || !programs->blur || !programs->secondBlur)
				return nullptr;
		}
		return programs;
	}

	/** @brief The engine targets the passes read. Slots, stable for the session, so a new version of one is not a change here. */
	struct Targets
	{
		FrameAnchors::Texture main, mask, albedo, normal, depth;

		bool operator==(const Targets&) const = default;
		explicit operator bool() const { return main && mask && albedo && normal && depth; }
	};

	/** @brief kMAIN, the GBuffer masks, albedo and normals, and the final depth copy. */
	Targets ImportTargets()
	{
		return { FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN)), FrameAnchors::EngineTexture(FrameAnchors::Colour(MASKS)), FrameAnchors::EngineTexture(FrameAnchors::Colour(ALBEDO)),
			FrameAnchors::EngineTexture(FrameAnchors::Colour(NORMALROUGHNESS)), FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY)) };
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
	};

	/** @brief The render size, at least one texel. */
	Vars::Extent2D RenderExtent(const RenderGraph::Frame::Inputs& a_in)
	{
		const auto render = a_in.Get(Vars::RenderSize());
		return { (std::max)(render.width, 1u), (std::max)(render.height, 1u) };
	}

	/** @brief What a registration is made for: the mode's programs, the imported targets and the working textures' extent. */
	struct Shape
	{
		std::shared_ptr<const ModePrograms> programs;
		Targets targets;
		Vars::Extent2D extent{};

		bool operator==(const Shape&) const = default;
	};

	/** @brief The registration for a new shape, when a revision starts. Only the shape's mode has passes. */
	bool MakeClient(const std::shared_ptr<const Fixed>& a_fixed, const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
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
		const auto& targets = a_shape.targets;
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
		a_client.passes = builder.TakeOrFatal(ORGSubsurfaceScattering::kName);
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
			ORGSubsurfaceScattering::Get().NoteRan();
		};
		logger::info("[ORG] Subsurface Scattering: a client for the next revision ({} blur, working textures {}x{}{})", ModeName(mode), a_shape.extent.width,
			a_shape.extent.height, a_fixed->diffuseNoAlbedo->FramePlaceable() ? "" : ", kept apart");
		return true;
	}
}

struct ORGSubsurfaceScattering::Impl
{
	std::shared_ptr<const Fixed> fixed;
	// Declared at Setup and kept. A new mode is a program built off the render thread and a new client, in one revision.
	RenderGraph::Frame::DeclaredProgram<ModePrograms> program;
	RenderGraph::Frame::DeclaredClient client;
	// The engine targets' slots, taken at setup. They never change in a session.
	Targets targets;
	// Whether this frame's DeferredPasses epoch ran the passes.
	bool ranThisFrame = false;
	// A frame that ran no passes, logged once.
	bool lagLogged = false;
};

ORGSubsurfaceScattering::ORGSubsurfaceScattering() = default;
ORGSubsurfaceScattering::~ORGSubsurfaceScattering() = default;

void ORGSubsurfaceScattering::Setup(const D3D11_TEXTURE2D_DESC& a_desc)
{
	// Once a session.
	auto* host = BeginSetup();
	if (!host)
		return;
	try {
		using namespace RenderGraph::Frame;
		const auto& settings = globals::features::subsurfaceScattering.settings;
		auto fixed = std::make_shared<Fixed>();
		// Deferred::pointSampler's description.
		fixed->pointSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointClamp);
		// kMAIN's description on the render size: the albedo-free copy and the blur's temporary hold what the world drew,
		// and the shaders read them by pixel or at UVs over the render size. A new size is a new version of
		// each and registers the client again, and the revision switches in with its builds.
		const auto onRender = [a_desc](const Inputs& a_in) {
			const auto render = RenderExtent(a_in);
			D3D11_TEXTURE2D_DESC desc = a_desc;
			desc.Width = render.width;
			desc.Height = render.height;
			return desc;
		};
		// Both are Transient, so they may share memory with others. CS_ORG_SSS_KEEP_APART=1 gives the albedo-free copy its own.
		const bool keepApart = Switches::On("CS_ORG_SSS_KEEP_APART");
		fixed->diffuseNoAlbedo = DeclareTexture2D("SSS::DiffuseNoAlbedo", SizedDesc2D{ DependsOn(Vars::RenderSize()), onRender },
			keepApart ? GraphResources::Options{ .lifetime = GraphResources::Lifetime::History, .birth = Birth::Zero() } :
						GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient });
		fixed->blurTemp = DeclareTexture2D("SSS::BlurHorizontalTemp", SizedDesc2D{ DependsOn(Vars::RenderSize()), onRender },
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient },
			ExistsWhen(DependsOn(settings.SSMode), [](const Inputs& a_in) { return ModeOf(a_in.Get(globals::features::subsurfaceScattering.settings.SSMode)) != kBurley; }));
		fixed->latch = RenderGraph::MakeLatch("cs.subsurface.latch", static_cast<std::uint32_t>(sizeof(LatchData)));
		fixed->gate = RenderGraph::RunGate::Create("cs.subsurface.dispatch", kSkinRects);
		if (!fixed->pointSampler)
			Fatal("its sampler could not be made");
		auto made = std::make_unique<Impl>();
		// The engine's targets are declared before any feature's setup, so a missing slot is an error.
		made->targets = ImportTargets();
		if (!made->targets)
			Fatal(fmt::format("an engine target has no slot (main {}, masks {}, albedo {}, normals {}, depth {})", static_cast<bool>(made->targets.main),
				static_cast<bool>(made->targets.mask), static_cast<bool>(made->targets.albedo), static_cast<bool>(made->targets.normal),
				static_cast<bool>(made->targets.depth)));
		// The mode picks the programs. They are built on the programs lane, before the revision that needs them starts.
		made->program = DeclareProgram(
			"SubsurfaceScattering::Programs", DependsOn(settings.SSMode),
			[](const Inputs& a_in) { return ModeOf(a_in.Get(globals::features::subsurfaceScattering.settings.SSMode)); },
			[device = org::host::Device(*host), common = ResolveCommonDefines()](const int& a_mode) { return LoadModePrograms(device, a_mode, common); });
		if (!made->program)
			Fatal("its programs could not be made");
		const std::shared_ptr<const Fixed> shared = fixed;
		auto* self = made.get();
		// Registered at setup's build, so the first frame has it. A frame whose stage lags draws nothing.
		// The working textures' size is part of the key, so a new display size registers the client again.
		auto dependencies = DependsOn(settings.SSMode, Vars::RenderSize());
		made->client = DeclareClient<Shape>(
			kClientId, std::move(dependencies),
			[self](const Inputs& a_in) -> std::optional<Shape> {
				return Shape{ self->program.For(a_in), self->targets, RenderExtent(a_in) };
			},
			[shared](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return MakeClient(shared, a_shape, a_client); });
		made->fixed = shared;
		impl = std::move(made);
		logger::info("[ORG] Subsurface Scattering runs on the render graph ({}x{}, {} blur); its programs, client and working textures follow the frame revisions",
			a_desc.Width, a_desc.Height, ModeName(ModeOf(Inputs(nullptr).Get(settings.SSMode))));
	} catch (const std::exception& e) {
		Fatal(fmt::format("setup threw: {}", e.what()));
	}
}

void ORGSubsurfaceScattering::NoteRan()
{
	if (impl)
		impl->ranThisFrame = true;
}

void ORGSubsurfaceScattering::AfterDeferredPasses()
{
	if (!IsActive())
		return;
	// A frame whose commit did not run (its stage lags, or it drew no skin) draws nothing more.
	if (!std::exchange(impl->ranThisFrame, false) && !std::exchange(impl->lagLogged, true))
		logger::info("[ORG] Subsurface Scattering: a frame ran no passes (its stage lags behind the client); it draws nothing (logged once)");
}

