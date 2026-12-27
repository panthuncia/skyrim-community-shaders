// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/HDRDisplay/HDRDisplayPasses.h"

#include <winrt/base.h>

#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include "EnginePorts/UiTargets.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/SegmentId.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"
#include "Util.h"
#include "Utils/Logging.h"

#include <Render/LatchBlock.h>
#include <rhi_helpers.h>

#include "RenderGraph/Frame/Declare.h"

#include <array>
#include <optional>
#include <utility>

namespace
{
	namespace Vars = RenderGraph::Frame::Vars;

	constexpr std::size_t kTextureCount = static_cast<std::size_t>(HDRDisplayPasses::Texture::Count);

	/** @brief The declared twins, kept for the session: their ids are published once. An entry is null before its declaration. */
	std::array<RenderGraph::Frame::DeclaredTexture2D, kTextureCount>& Twins()
	{
		static std::array<RenderGraph::Frame::DeclaredTexture2D, kTextureCount> s_twins;
		return s_twins;
	}

	const RenderGraph::Frame::DeclaredTexture2D& Twin(HDRDisplayPasses::Texture a_texture) { return Twins()[static_cast<std::size_t>(a_texture)]; }

	constexpr const char* kClientId = "cs.hdr";
	constexpr const char* kShader = "HDRDisplay/HDROutputCS.hlsl";
	constexpr const char* kClearShader = "HDRDisplay/ClearSceneCS.hlsl";
	// ClearSceneCS's and HDROutputCS's numthreads.
	constexpr std::uint32_t kGroupSize = 8;
	// The scene clear, composite, back buffer copy and UI clear take order keys from here up.
	constexpr std::int32_t kOrderBase = 100;
	// The run gate's entries. Every pass is gated: the UI stage runs them on every frame, also when ApplyHDR did not tap.
	constexpr std::uint32_t kSceneClearEntry = 0;  // a movie frame's scene clear
	constexpr std::uint32_t kOutputEntry = 1;
	constexpr std::uint32_t kCopyEntry = 2;
	constexpr std::uint32_t kUiClearEntry = 3;
	constexpr std::uint32_t kCleanEntry = 4;  // the clean composite, on frames with the menu open
	constexpr std::uint32_t kGateEntries = 5;
	// The latch holds the display composite's constants, then the clean composite's (the same with omitUI set).
	constexpr std::uint32_t kCleanOffset = static_cast<std::uint32_t>(sizeof(HDRDisplay::HDRDataCB));

	using ShaderBindings::Handle;

	// In HDR_OUTPUT_RESOURCES order.
	struct OutputBlock
	{
		SharedConstants::Handles shared;
		Handle scene, ui, output;
		ShaderBindings::Latch perFrame;
	};
	static_assert(sizeof(OutputBlock) == 36, "matches the shader's push block (check-dual-target-shaders reports 36 bytes)");
	static_assert(sizeof(HDRDisplay::HDRDataCB) == 32, "the shader's HDROutputConstants, in 16-byte rows");

	struct ClearBlock
	{
		Handle scene;
	};

	/** @brief What the client's registration depends on: variables, and kFRAMEBUFFER's slot (stable once the target set has it). */
	struct CompositeKey
	{
		Vars::Extent2D display{};
		FrameAnchors::Texture backBuffer;  // empty before the target set took the back buffer: no copy pass
		bool operator==(const CompositeKey&) const = default;
	};

	/** @brief What one registration was made from. The commit reads the adopted one's. */
	struct Inputs
	{
		std::shared_ptr<const ComputeProgram> program;
		FrameAnchors::Texture scene, ui, output;
		FrameAnchors::Texture clean;       // the clean output
		FrameAnchors::Texture backBuffer;  // kFRAMEBUFFER's slot; null means no copy pass
		// ClearSceneCS clears any float4 UAV, so it clears both the scene and the UI texture.
		std::shared_ptr<const ComputeProgram> clearProgram;
		std::uint32_t groupsX = 0, groupsY = 0;  // over the display size
	};

	ComputeProgram::Desc ProgramDesc()
	{
		return { .source = kShader, .constantWords = ShaderBindings::Words<OutputBlock>() };
	}

	/**
	* @brief The movie scene clear, the composite, the clean composite, the back buffer copy, then the UI clear after both composites
	* read it.
	* Each pass runs only on runs whose commit opened its gate entry.
	*/
	RenderGraph::AnchorPasses::Builder MakePasses(const Inputs& a_in, std::shared_ptr<const org::LatchBlock> a_latch, std::shared_ptr<const RenderGraph::RunGate> a_gate)
	{
		using RenderGraph::AnchorPasses::Bind;
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::HDROutput, kClientId, kOrderBase, std::move(a_latch), std::move(a_gate));
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "scene-clear",
			.program = a_in.clearProgram,
			.bindings = { Bind::Uav(a_in.scene) },
			.gate = kSceneClearEntry });
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "output",
			.program = a_in.program,
			.bindings = { Bind::Shared(), Bind::Srv(a_in.scene), Bind::Srv(a_in.ui), Bind::Uav(a_in.output), Bind::Latch(0) },
			.gate = kOutputEntry });
		// The shader skips the UI texture with omitUI set, but its binding still needs a handle.
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "clean-output",
			.program = a_in.program,
			.bindings = { Bind::Shared(), Bind::Srv(a_in.scene), Bind::Srv(a_in.ui), Bind::Uav(a_in.clean), Bind::Latch(kCleanOffset) },
			.gate = kCleanEntry });
		if (a_in.backBuffer)
			builder.Add(RenderGraph::AnchorPasses::Copy{
				.name = "back-buffer",
				.source = a_in.output,
				.target = a_in.backBuffer,
				.gate = kCopyEntry });
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "ui-clear", .program = a_in.clearProgram, .bindings = { Bind::Uav(a_in.ui) }, .gate = kUiClearEntry });
		return builder;
	}
}

// C4324: the aligned HDR constants pad the struct.
#pragma warning(push)
#pragma warning(disable: 4324)
struct HDRDisplayPasses::Impl
{
	// Queued at setup.
	RenderGraph::Programs::Fixed<ComputeProgram> program;
	std::shared_ptr<org::LatchBlock> latch;

	RenderGraph::Programs::Fixed<ComputeProgram> clearProgram;
	std::shared_ptr<RenderGraph::RunGate> gate;
	bool clearScene = false;  // this frame's commit opens the scene clear

	// Declare keeps each registration's inputs. The commit reads the adopted one's (Adopted()): null before the first, and once a
	// revision drops the client.
	RenderGraph::Frame::DeclaredClientOf<const Inputs> client;

	HDRDisplay::HDRDataCB constants{};
	// This frame's clean composite: its constants, and whether the commit opens its pass.
	HDRDisplay::HDRDataCB cleanConstants{};
	bool composeClean = false;
	// Why a frame composed nothing, each reason logged once.
	Util::ReasonLog lagReasons{ "[ORG] HDR Display" };
};
#pragma warning(pop)

HDRDisplayPasses::HDRDisplayPasses() = default;
HDRDisplayPasses::~HDRDisplayPasses() = default;

namespace
{
	/** @brief The registration for a_key and its inputs. Null is fatal (Declare.h). */
	std::shared_ptr<const Inputs> MakeComposite(HDRDisplayPasses::Impl& a_state, const CompositeKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		const auto& self = HDRDisplayPasses::Get();
		auto inputs = std::make_shared<Inputs>();
		inputs->program = a_state.program.Get();
		inputs->scene = self.Slot(HDRDisplayPasses::Texture::Scene);
		inputs->output = self.Slot(HDRDisplayPasses::Texture::Output);
		// Scaleform, Bink and the ImGui overlay draw into the same slot (Engine::UiTargets).
		inputs->ui = self.Slot(HDRDisplayPasses::Texture::Ui);
		inputs->clean = self.Slot(HDRDisplayPasses::Texture::CleanOutput);
		// The composite goes into kFRAMEBUFFER's slot, which the present copies into the swap chain. Both have the swap chain's format.
		if (a_key.backBuffer) {
			if (const auto format = Twin(HDRDisplayPasses::Texture::Output)->Desc().Format; a_key.backBuffer.Format() != rhi::helpers::ToRHI(format)) {
				logger::error("[ORG] HDR Display: the back buffer (RHI format {}) and the output (DXGI format {}) differ in format",
					static_cast<int>(a_key.backBuffer.Format()), static_cast<int>(format));
				return nullptr;
			}
			inputs->backBuffer = a_key.backBuffer;
		}
		inputs->clearProgram = a_state.clearProgram.Get();
		inputs->groupsX = HDRDisplayPasses::Groups(a_key.display.width);
		inputs->groupsY = HDRDisplayPasses::Groups(a_key.display.height);

		auto builder = MakePasses(*inputs, a_state.latch, a_state.gate);
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("HDR Display");
		a_client.gates = { a_state.gate };
		// The newest registration's commit runs for the one the schedule holds (it taps by id), so the commit reads the adopted inputs.
		logger::info("[ORG] HDR Display: the composite is registered for the next revision ({}x{}, back buffer copy {})", a_key.display.width,
			a_key.display.height, inputs->backBuffer ? "on the graph" : "not on the graph");
		return inputs;
	}
}

void HDRDisplayPasses::Setup()
{
	if (!BeginSetup())
		return;
	// Hot reload swaps the pipeline in place (RenderGraphRuntime::RequestShaderReload), so the program is queued once.
	auto state = std::make_unique<Impl>();
	state->program = RenderGraph::Programs::Queue("HDRDisplay", ProgramDesc());
	state->latch = RenderGraph::MakeLatch("cs.hdr.latch", static_cast<std::uint32_t>(2 * sizeof(HDRDisplay::HDRDataCB)));
	state->gate = RenderGraph::RunGate::Create("cs.hdr.gate", kGateEntries);
	state->clearProgram = RenderGraph::Programs::Queue("HDRDisplay",
		ComputeProgram::Desc{ .source = kClearShader, .constantWords = ShaderBindings::Words<ClearBlock>(), .commonDefines = false });
	impl = std::move(state);

	using RenderGraph::Frame::DependsOn;
	impl->client = RenderGraph::Frame::DeclareClient<CompositeKey, const Inputs>(
		kClientId, DependsOn(Vars::DisplaySize()),
		[](const RenderGraph::Frame::Inputs& a_in) -> std::optional<CompositeKey> {
			auto& self = Get();
			if (!self.impl)
				return std::nullopt;
			// Registered whatever the HDR state, so an HDR switch never leaves a frame without its registration. Only an HDR frame
			// (ApplyHDR) runs the anchor, so an SDR frame commits nothing.
			// kFRAMEBUFFER's slot: the target set declares it at Engine::Setup, before the setup evaluation. Compose is
			// fatal without it.
			FrameAnchors::Texture backBuffer = RenderGraph::Engine::UiTargets::Current(a_in).backBuffer;
			return CompositeKey{ a_in.Get(Vars::DisplaySize()), std::move(backBuffer) };
		},
		[](const CompositeKey& a_key, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const Inputs> {
			auto& self = Get();
			auto inputs = self.impl ? MakeComposite(*self.impl, a_key, a_client) : nullptr;
			if (!inputs)
				return nullptr;
			a_client.commit = [](const FrameAnchors::Point&) {
				auto& owner = Get();
				if (!owner.impl)
					return;
				auto& current = *owner.impl;
				const auto held = current.client.Adopted();
				if (!held)
					return;
				current.latch->WriteValue(RenderGraph::RunGate::Current(), 0, current.constants);
				const auto& in = *held;
				// Every run closes the gate first, so only a movie frame's run clears.
				if (current.clearScene)
					current.gate->OpenDispatch(kSceneClearEntry, in.groupsX, in.groupsY, 1);
				current.gate->OpenDispatch(kOutputEntry, in.groupsX, in.groupsY, 1);
				if (current.composeClean) {
					current.latch->WriteValue(RenderGraph::RunGate::Current(), kCleanOffset, current.cleanConstants);
					current.gate->OpenDispatch(kCleanEntry, in.groupsX, in.groupsY, 1);
				}
				if (in.backBuffer)
					current.gate->OpenDraw(kCopyEntry);
				current.gate->OpenDispatch(kUiClearEntry, in.groupsX, in.groupsY, 1);
			};
			return inputs;
		},
		[](const CompositeKey& a_key, const Inputs& a_inputs) {
			logger::info("[ORG] HDR Display composes on the render graph from this frame ({}x{}, back buffer copy {})", a_key.display.width,
				a_key.display.height, a_inputs.backBuffer ? "on the graph" : "not on the graph");
		});
}

void HDRDisplayPasses::Declare(Texture a_texture, const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name)
{
	auto& twin = Twins()[static_cast<std::size_t>(a_texture)];
	// Its id is published once, for the session.
	if (twin) {
		if (twin->Desc().Format != a_desc.Format)
			Fatal(fmt::format("{} was declared in format {} and is asked for in format {}; a declared texture keeps its format", a_name,
				static_cast<int>(twin->Desc().Format), static_cast<int>(a_desc.Format)));
		return;
	}
	using GraphResources::Export;
	const auto exported = a_texture == Texture::Ui ? Export::RTV : Export::None;
	// Every reader (frame generation's copy, the screenshot) runs only on HDR frames, so with HDR off it is one texel.
	twin = RenderGraph::Frame::DeclareTexture2D(a_name, RenderGraph::Frame::DisplaySized(a_desc),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = exported },
		RenderGraph::Frame::ExistsWhen(RenderGraph::Frame::Vars::HdrEnabled()));
	if (!twin->Versioned())
		Fatal(fmt::format("{} could not be declared on the render graph", a_name));
	// The composite, Bink, Scaleform, Upscaling's hudless copy and the screenshot declare it in their graphs, by its slot.
	PublishedResources::Publish(*twin);
	const auto& desc = twin->Desc();
	logger::info("[ORG] HDR Display: {} is a graph texture ({}x{}, DXGI format {}), declared on the display size", a_name, desc.Width, desc.Height,
		static_cast<int>(desc.Format));
}

ID3D11Texture2D* HDRDisplayPasses::UiTexture() const
{
	const auto& twin = Twin(Texture::Ui);
	return twin ? twin->D3D11() : nullptr;
}

ID3D11RenderTargetView* HDRDisplayPasses::UiTarget() const
{
	const auto& twin = Twin(Texture::Ui);
	return twin ? twin->RTV() : nullptr;
}

FrameAnchors::Texture HDRDisplayPasses::Slot(Texture a_texture) const
{
	const auto& twin = Twin(a_texture);
	return twin ? FrameAnchors::Texture(twin->Name(), twin->Versioned()) : FrameAnchors::Texture();
}

bool HDRDisplayPasses::TakeUIClear()
{
	return std::exchange(uiCleared, false);
}

void HDRDisplayPasses::Compose(const HDRDisplay::HDRDataCB& a_constants, bool a_clearScene, bool a_clean)
{
	uiCleared = false;
	if (!IsActive())
		return;

	auto& state = *impl;
	// The setup build holds the registration, adopted at setup, so every frame has one.
	const auto held = state.client.Adopted();
	if (!held)
		Fatal("an HDR frame has no adopted composite");
	if (!held->backBuffer)
		Fatal("the composite has no kFRAMEBUFFER slot to copy into");
	// A stage that runs an older schedule than the client lags: this frame composes nothing. One that never will is fatal.
	const auto place = FrameAnchors::Place(kClientId, FrameAnchors::Anchor::HDROutput);
	if (!place.draws) {
		if (!place.MayLag())
			Fatal(fmt::format("the UI stage will never hold the composite ({})", FrameAnchors::ReasonName(place.reason)));
		state.lagReasons.Report(fmt::format("this frame composes nothing (the UI stage lags: {})", FrameAnchors::ReasonName(place.reason)));
		return;
	}
	state.constants = a_constants;
	state.composeClean = a_clean;
	state.cleanConstants = a_constants;
	state.cleanConstants.omitUI = 1.0f;
	state.clearScene = a_clearScene;
	const auto ran = FrameAnchors::Run(FrameAnchors::Anchor::HDROutput);
	state.clearScene = false;
	if (state.composeClean)
		cleanFrame = globals::state->frameCount;
	state.composeClean = false;
	if (!ran)
		Fatal(fmt::format("the HDROutput anchor did not run its scheduled composite (status {})", static_cast<int>(ran.status)));
	uiCleared = true;
}

RenderGraph::AnchorPasses::Dispatch HDRDisplayPasses::CleanComposite(std::string a_name, FrameAnchors::Texture a_target, std::uint32_t a_latchOffset,
	std::uint32_t a_gate) const
{
	using RenderGraph::AnchorPasses::Bind;
	if (!impl)
		Fatal("a composite without the UI is asked for before setup");
	return { .name = std::move(a_name),
		.program = impl->program.Get(),
		.bindings = { Bind::Shared(), Bind::Srv(Slot(Texture::Scene)), Bind::Srv(Slot(Texture::Ui)), Bind::Uav(std::move(a_target)), Bind::Latch(a_latchOffset) },
		.gate = a_gate };
}

HDRDisplay::HDRDataCB HDRDisplayPasses::CleanConstants()
{
	auto constants = globals::features::hdrDisplay.FrameHDRData();
	constants.omitUI = 1.0f;
	return constants;
}

std::uint32_t HDRDisplayPasses::Groups(std::uint32_t a_extent)
{
	return Util::DivideRoundUp(a_extent, kGroupSize);
}

FrameAnchors::Texture HDRDisplayPasses::CleanOutputThisFrame() const
{
	return cleanFrame == globals::state->frameCount ? Slot(Texture::CleanOutput) : FrameAnchors::Texture{};
}
