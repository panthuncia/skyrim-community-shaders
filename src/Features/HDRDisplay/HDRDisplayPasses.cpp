#include "Features/HDRDisplay/HDRDisplayPasses.h"

#include <winrt/base.h>

#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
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

#include "RenderGraph/Frame/Declare.h"

#include <array>
#include <optional>
#include <utility>

namespace
{
	namespace Vars = RenderGraph::Frame::Vars;

	/** @brief Null before the declaration. */
	RenderGraph::Frame::DeclaredTexture2D& Twin(HDRDisplayPasses::Texture a_texture)
	{
		static std::array<RenderGraph::Frame::DeclaredTexture2D, static_cast<std::size_t>(HDRDisplayPasses::Texture::Count)> s_twins;
		return s_twins[static_cast<std::size_t>(a_texture)];
	}

	constexpr const char* kClientId = "cs.hdr";
	constexpr const char* kShader = "HDRDisplay/HDROutputCS.hlsl";
	constexpr const char* kClearShader = "HDRDisplay/ClearSceneCS.hlsl";
	// Both shaders' numthreads.
	constexpr std::uint32_t kGroupSize = 8;
	constexpr std::int32_t kOrderBase = 100;
	// The run gate's entries. Every pass is gated, since the UI stage runs them on every frame.
	constexpr std::uint32_t kSceneClearEntry = 0;
	constexpr std::uint32_t kOutputEntry = 1;
	constexpr std::uint32_t kCopyEntry = 2;
	constexpr std::uint32_t kUiClearEntry = 3;
	constexpr std::uint32_t kCleanEntry = 4;
	constexpr std::uint32_t kGateEntries = 5;
	// The latch holds the composite's constants, then the clean composite's.
	constexpr std::uint32_t kCleanOffset = static_cast<std::uint32_t>(sizeof(HDRDisplay::HDRDataCB));

	using ShaderBindings::Handle;

	// In HDR_OUTPUT_RESOURCES order.
	struct OutputBlock
	{
		SharedConstants::Handles shared;
		Handle scene, ui, output;
		ShaderBindings::Latch perFrame;
	};
	static_assert(sizeof(OutputBlock) == 32, "matches the shader's push block (validate-shaders.py reports 32 bytes)");
	static_assert(sizeof(HDRDisplay::HDRDataCB) == 32, "the shader's HDROutputConstants, in 16-byte rows");

	struct ClearBlock
	{
		Handle scene;
	};

	struct CompositeKey
	{
		Vars::Extent2D display{};
		FrameAnchors::Texture backBuffer;  // empty before the target set took the back buffer
		bool operator==(const CompositeKey&) const = default;
	};

	/** @brief What the commit reads of the adopted registration. */
	struct Inputs
	{
		bool copies = false;                     // into the back buffer
		std::uint32_t groupsX = 0, groupsY = 0;  // over the display size
	};
}

// C4324: the aligned HDR constants pad the struct.
#pragma warning(push)
#pragma warning(disable: 4324)
struct HDRDisplayPasses::Impl
{
	RenderGraph::Programs::Fixed<ComputeProgram> program;
	std::shared_ptr<org::LatchBlock> latch;

	RenderGraph::Programs::Fixed<ComputeProgram> clearProgram;
	std::shared_ptr<RenderGraph::RunGate> gate;
	bool clearScene = false;

	RenderGraph::Frame::DeclaredClientOf<const Inputs> client;

	HDRDisplay::HDRDataCB constants{};
	bool composeClean = false;
	Util::ReasonLog lagReasons{ "[ORG] HDR Display" };
};
#pragma warning(pop)

HDRDisplayPasses::HDRDisplayPasses() = default;
HDRDisplayPasses::~HDRDisplayPasses() = default;

namespace
{
	std::shared_ptr<const Inputs> MakeComposite(HDRDisplayPasses::Impl& a_state, const CompositeKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		using Texture = HDRDisplayPasses::Texture;
		using RenderGraph::AnchorPasses::Bind;
		using RenderGraph::AnchorPasses::Dispatch;
		const auto& self = HDRDisplayPasses::Get();
		const auto scene = self.Slot(Texture::Scene), output = self.Slot(Texture::Output), ui = self.Slot(Texture::Ui);
		const auto program = a_state.program.Get(), clearProgram = a_state.clearProgram.Get();
		// Each pass runs only when the commit opened its gate entry.
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::HDROutput, kClientId, kOrderBase, a_state.latch, a_state.gate);
		builder.Add(Dispatch{ .name = "scene-clear", .program = clearProgram, .bindings = { Bind::Uav(scene) }, .gate = kSceneClearEntry });
		builder.Add(Dispatch{ .name = "output",
			.program = program,
			.bindings = { Bind::Shared(), Bind::Srv(scene), Bind::Srv(ui), Bind::Uav(output), Bind::Latch(0) },
			.gate = kOutputEntry });
		// The shader skips the UI texture with omitUI set, but its binding still needs a handle.
		builder.Add(self.CleanComposite("clean-output", self.Slot(Texture::CleanOutput), kCleanOffset, kCleanEntry));
		if (a_key.backBuffer)
			builder.Add(RenderGraph::AnchorPasses::Copy{ .name = "back-buffer", .source = output, .target = a_key.backBuffer, .gate = kCopyEntry });
		builder.Add(Dispatch{ .name = "ui-clear", .program = clearProgram, .bindings = { Bind::Uav(ui) }, .gate = kUiClearEntry });
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("HDR Display");
		logger::info("[ORG] HDR Display: the composite is registered for the next revision ({}x{}, back buffer copy {})", a_key.display.width,
			a_key.display.height, a_key.backBuffer ? "on the graph" : "not on the graph");
		return std::make_shared<const Inputs>(Inputs{ static_cast<bool>(a_key.backBuffer), HDRDisplayPasses::Groups(a_key.display.width),
			HDRDisplayPasses::Groups(a_key.display.height) });
	}
}

namespace
{
	/** @brief The persistent, published textures. Their readers run only on HDR frames, so with HDR off each is one texel. */
	void DeclareTextures()
	{
		using Texture = HDRDisplayPasses::Texture;
		using GraphResources::Export;
		struct Row
		{
			Texture texture;
			const char* name;
			DXGI_FORMAT format;
			Export d3d11 = Export::None;
		};
		// The composite is copied into the back buffer, and a copy needs equal formats. The UI is SDR, and 8 bits round its near-black edges to zero.
		const auto backBuffer = RenderGraph::Engine::Targets::FramebufferFormat();
		const Row rows[] = {
			{ Texture::Scene, "HDR::HdrTexture", DXGI_FORMAT_R16G16B16A16_FLOAT },
			{ Texture::Output, "HDR::OutputTexture", backBuffer },
			{ Texture::CleanOutput, "HDR::CleanOutput", backBuffer },
			{ Texture::Ui, "HDR::UiTexture", DXGI_FORMAT_R8G8B8A8_UNORM, Export::RTV },
		};
		for (const auto& row : rows) {
			const D3D11_TEXTURE2D_DESC desc{ .Width = 1,
				.Height = 1,
				.MipLevels = 1,
				.ArraySize = 1,
				.Format = row.format,
				.SampleDesc = { .Count = 1 },
				.Usage = D3D11_USAGE_DEFAULT,
				.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS };
			auto& twin = Twin(row.texture);
			twin = RenderGraph::Frame::DeclareTexture2D(row.name, RenderGraph::Frame::DisplaySized(desc),
				GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = row.d3d11 }, RenderGraph::Frame::ExistsWhen(Vars::HdrEnabled()));
			if (!twin->Versioned())
				RenderGraph::Fatal(HDRDisplayPasses::kName, fmt::format("{} could not be declared on the render graph", row.name));
			PublishedResources::Publish(*twin);
		}
	}
}

void HDRDisplayPasses::Setup()
{
	if (!BeginSetup())
		return;
	DeclareTextures();
	auto state = std::make_unique<Impl>();
	state->program = RenderGraph::Programs::Queue("HDRDisplay", ComputeProgram::Desc{ .source = kShader, .constantWords = ShaderBindings::Words<OutputBlock>() });
	state->latch = RenderGraph::MakeLatch("cs.hdr.latch", static_cast<std::uint32_t>(2 * sizeof(HDRDisplay::HDRDataCB)));
	state->gate = RenderGraph::RunGate::Create("cs.hdr.gate", kGateEntries);
	state->clearProgram = RenderGraph::Programs::Queue("HDRDisplay",
		ComputeProgram::Desc{ .source = kClearShader, .constantWords = ShaderBindings::Words<ClearBlock>(), .commonDefines = false });
	impl = std::move(state);

	using RenderGraph::Frame::DependsOn;
	impl->client = RenderGraph::Frame::DeclareClient<CompositeKey, const Inputs>(
		kClientId, DependsOn(Vars::DisplaySize(), Vars::HdrEnabled()),
		[](const RenderGraph::Frame::Inputs& a_in) -> std::optional<CompositeKey> {
			// Registered whatever the HDR state, so an HDR switch never leaves a frame without its registration.
			return CompositeKey{ a_in.Get(Vars::DisplaySize()), RenderGraph::Engine::UiTargets::Current(a_in).backBuffer };
		},
		[](const CompositeKey& a_key, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const Inputs> {
			a_client.commit = [](const FrameAnchors::Point&) {
				auto& current = *Get().impl;
				const auto held = current.client.Adopted();
				if (!held)
					return;
				current.latch->WriteValue(RenderGraph::RunGate::Current(), 0, current.constants);
				const auto& in = *held;
				if (current.clearScene)
					current.gate->OpenDispatch(kSceneClearEntry, in.groupsX, in.groupsY, 1);
				current.gate->OpenDispatch(kOutputEntry, in.groupsX, in.groupsY, 1);
				if (current.composeClean) {
					auto clean = current.constants;
					clean.omitUI = 1.0f;
					current.latch->WriteValue(RenderGraph::RunGate::Current(), kCleanOffset, clean);
					current.gate->OpenDispatch(kCleanEntry, in.groupsX, in.groupsY, 1);
				}
				if (in.copies)
					current.gate->OpenDraw(kCopyEntry);
				current.gate->OpenDispatch(kUiClearEntry, in.groupsX, in.groupsY, 1);
			};
			return MakeComposite(*Get().impl, a_key, a_client);
		},
		[](const CompositeKey& a_key, const Inputs& a_inputs) {
			logger::info("[ORG] HDR Display composes on the render graph from this frame ({}x{}, back buffer copy {})", a_key.display.width,
				a_key.display.height, a_inputs.copies ? "on the graph" : "not on the graph");
		});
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
	// The setup build holds the registration, so every frame has one.
	const auto held = state.client.Adopted();
	if (!held)
		Fatal("an HDR frame has no adopted composite");
	if (!held->copies)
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
