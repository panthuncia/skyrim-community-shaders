#include "SkylightingPasses.h"

#include "RenderGraph/Fatal.h"

#include "Deferred.h"
#include "Features/Skylighting.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"

#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/ExternalTextureResource.h>
#include <rhi_helpers.h>

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.skylighting";
	constexpr const char* kShader = "Skylighting/UpdateProbesCS.hlsl";
	constexpr std::size_t kVolumes = 5;
	// The run gate's entries.
	constexpr std::uint32_t kUpdateEntry = 0;
	constexpr std::uint32_t kZenithEntry = 1;
	constexpr std::uint32_t kGateEntries = 2;

	/** @brief The probe update's imports: the client's key. */
	struct Imports
	{
		FrameAnchors::Texture occlusion, shadowCascades, esramShadows;

		explicit operator bool() const { return occlusion && shadowCascades && esramShadows; }
		bool operator==(const Imports&) const = default;
	};

	/** @brief As UpdateProbesShadows in UpdateProbesCS.hlsl: float4 rows, tightly packed. */
	struct Shadows
	{
		float shadowProj[32];   // column_major, as stored
		float4 splitDistances;  // end xy, start zw
	};
	static_assert(sizeof(Shadows) == 9 * 16);

	/** @brief The sun's shadow projections and splits. Zero without shadow maps. */
	Shadows MakeShadows(const Skylighting& a_feature)
	{
		Shadows shadows{};
		Deferred::DirectionalShadowLightData light{};
		if (a_feature.sunMaskDrawn && globals::deferred->GetDirectionalShadowLightData(light)) {
			std::memcpy(shadows.shadowProj, &light.ShadowProj, sizeof(shadows.shadowProj));
			shadows.splitDistances = float4{ light.EndSplitDistances.x, light.EndSplitDistances.y, light.StartSplitDistances.x, light.StartSplitDistances.y };
		}
		return shadows;
	}

	// In list order.
	struct UpdateProbesBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Handle occlusion, shadowCascades, esramShadows, zenith;
		ShaderBindings::Handle volumes[kVolumes];
		ShaderBindings::Handle comparisonSampler;
		ShaderBindings::Handle shadows;
	};

	struct ClearBindings
	{
		org::DeclaredViewToken depth;
	};

	struct ClearFrame
	{
		std::uint32_t width = 0, height = 0;
		rhi::Format format = rhi::Format::Unknown;
	};

	/**
	* @brief Clears the map to 1.0 in every run, after the update read it, so DCLF's next shadow epoch draws into an empty map.
	*/
	class OcclusionClearPass final : public org::TypedRenderGraphPass<OcclusionClearPass, ClearFrame, ClearBindings>
	{
	public:
		OcclusionClearPass(const GraphResources::Texture2D& a_map, rhi::Format a_format) :
			map(RenderGraph::AnchorPasses::TextureOf(a_map)), frame{ a_map.Desc().Width, a_map.Desc().Height, a_format } {}

		ClearBindings Declare(org::PassBuilder& a_builder) { return { a_builder.DepthReadWrite(map).View() }; }

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, map.Key()); }

		ClearFrame Prepare(const ClearBindings&, const org::PassPrepareContext&) const { return frame; }

		static void Record(const ClearBindings& a_bindings, const ClearFrame& a_frame, org::PassRecordContext& a_recording)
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
			begin.debugName = "Skylighting::OcclusionClear";
			auto& commands = a_recording.Commands();
			commands.BeginPass(begin);
			commands.EndPass();
		}

	private:
		FrameAnchors::Texture map;
		ClearFrame frame;
	};
}

struct SkylightingPasses::Impl
{
	std::array<std::uint32_t, 3> groups{};
	RenderGraph::Programs::Fixed<ComputeProgram> program;
	org::OwnedDescriptorBinding sampler;
	std::array<RenderGraph::Frame::DeclaredTexture3D, kVolumes> volumes;
	std::shared_ptr<org::LatchBlock> latch;
	std::shared_ptr<RenderGraph::RunGate> gate;
	// The sky occlusion map, and the zenith capture copied from it on zenith frames.
	std::unique_ptr<GraphResources::Texture2D> occlusion, zenith;
	rhi::Format clearFormat = rhi::Format::Unknown;  // the occlusion map's depth format
	RenderGraph::Frame::DeclaredClient client;

	std::optional<Shadows> pending;  // on a frame that updates
	// A run that clears the map is due.
	bool clearOcclusion = false;
	// This frame's map is the zenith capture, so the next run copies it before the update.
	bool copyZenith = false;
	// A run with the clear executed, so the map holds no unwritten memory and the update may read it.
	bool mapCleared = false;
	/** @brief What the last commit opened, until its stage is submitted. */
	struct Opened
	{
		bool zenith = false, clear = false, update = false;
	} opened;

	/** @brief Fields are empty until the engine made its shadow maps. */
	Imports ImportsNow() const
	{
		return Imports{ RenderGraph::AnchorPasses::TextureOf(*occlusion),
			FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM)),
			FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM)) };
	}

	bool MakeClient(const Imports& a_imports, FrameAnchors::ClientDesc& a_client)
	{
		namespace AnchorPasses = RenderGraph::AnchorPasses;
		// The zenith copy, then the update at -1, before IBL. The clear at 0 touches nothing IBL uses.
		AnchorPasses::Builder builder(FrameAnchors::Anchor::Prepass, kClientId, -2, latch, gate);
		auto zenithCopy = AnchorPasses::CopyOf("copy-zenith", *occlusion, *zenith, occlusion->Desc().Width, occlusion->Desc().Height);
		zenithCopy.gate = kZenithEntry;
		builder.Add(std::move(zenithCopy));
		// The shader reads the cascades as one Texture2DArray, so they take the whole-array view.
		using AnchorPasses::Bind;
		std::vector<Bind> probeBindings{ Bind::Shared(), Bind::Srv(a_imports.occlusion), Bind::SrvArray(a_imports.shadowCascades),
			Bind::SrvArray(a_imports.esramShadows), Bind::Srv(*zenith) };
		for (const auto& volume : volumes)
			probeBindings.push_back(Bind::Uav(*volume));
		probeBindings.push_back(Bind::Handle(sampler.Index()));
		probeBindings.push_back(Bind::Constants(0));
		builder.Add(AnchorPasses::Dispatch{ .name = "update-probes", .program = program.Get(), .bindings = std::move(probeBindings), .gate = kUpdateEntry });
		builder.Add("clear-occlusion", FrameAnchors::PassKind::Render, [this]() -> std::shared_ptr<org::RenderPass> {
			return std::make_shared<OcclusionClearPass>(*occlusion, clearFormat);
		});
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal("Skylighting");
		a_client.sharedConstants = true;
		a_client.gates = { gate };
		a_client.registerResources = [this](org::RenderGraph& a_graph) {
			for (const auto& volume : volumes)
				volume->Register(a_graph);
		};
		a_client.active = [this] { return pending.has_value() || clearOcclusion || copyZenith; };
		a_client.commit = [this](const FrameAnchors::Point&) {
			// The map holds the zenith capture this frame only. A clear stays due until it is submitted.
			opened = { .zenith = std::exchange(copyZenith, false), .clear = clearOcclusion, .update = pending.has_value() };
			if (opened.zenith)
				gate->OpenDraw(kZenithEntry);
			if (!pending)
				return;
			latch->WriteValue(RenderGraph::RunGate::Current(), 0, *pending);
			gate->OpenDispatch(kUpdateEntry, groups[0], groups[1], groups[2]);
			pending.reset();
		};
		a_client.executed = [this](const FrameAnchors::Point&) {
			const auto done = std::exchange(opened, {});
			if (done.clear) {
				clearOcclusion = false;
				mapCleared = true;
			}
			if (done.zenith)
				globals::features::skylighting.NoteZenithCopied();
			if (done.update)
				globals::features::skylighting.NoteProbesUpdated();
		};
		logger::info("[ORG] Skylighting: a client for the next revision (occlusion {}, shadow cascades {}, ESRAM shadows {})", a_imports.occlusion.Id(),
			a_imports.shadowCascades.Id(), a_imports.esramShadows.Id());
		return true;
	}
};

SkylightingPasses::SkylightingPasses() = default;
SkylightingPasses::~SkylightingPasses() = default;

void SkylightingPasses::Setup(const Skylighting& a_feature, const D3D11_TEXTURE2D_DESC& a_map, DXGI_FORMAT a_dsvFormat)
{
	if (!BeginSetup())
		return;

	const auto& dims = a_feature.probeArrayDims;
	auto next = std::make_unique<Impl>();
	next->groups = { Util::DivideRoundUp(dims[0], 8u), Util::DivideRoundUp(dims[1], 8u), dims[2] };
	next->program = RenderGraph::Programs::Queue("Skylighting", ComputeProgram::Desc{ .source = kShader, .constantWords = ShaderBindings::Words<UpdateProbesBlock>() });
	next->sampler = ShaderBindings::CreateSampler({ .compareEnable = true, .compareOp = rhi::CompareOp::LessEqual, .reduction = rhi::ReductionMode::Comparison });
	next->latch = RenderGraph::MakeLatch("cs.skylighting.latch", static_cast<std::uint32_t>(sizeof(Shadows)));
	next->gate = RenderGraph::RunGate::Create("cs.skylighting.gate", kGateEntries);
	// Drawn by DCLF's shadow epoch, which names its targets by their D3D11 texture and depth view.
	D3D11_TEXTURE2D_DESC mapDesc = a_map;
	mapDesc.MipLevels = 1;
	mapDesc.ArraySize = 1;
	mapDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	mapDesc.MiscFlags = 0;
	next->occlusion = std::make_unique<GraphResources::Texture2D>(mapDesc, std::string(kOcclusionId),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .d3d11 = GraphResources::Export::DSV });
	// Holds the last zenith capture. Nothing reads it before the first copy (Skylighting::zenith).
	next->zenith = std::make_unique<GraphResources::Texture2D>(mapDesc, std::string(kZenithId),
		GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
	// The shadow pipelines are built for the format of the engine's precipitation mask.
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
	next->occlusion->DSV()->GetDesc(&dsvDesc);
	if (dsvDesc.Format != a_dsvFormat)
		Fatal(fmt::format("the sky occlusion map's depth view is in format {}, the target's is {}", static_cast<int>(dsvDesc.Format), static_cast<int>(a_dsvFormat)));
	next->clearFormat = rhi::helpers::ToRHI(a_dsvFormat);
	// The reset state every version of the volumes is born in: unit SH (fully unoccluded), no accumulated frames, all 32 history bits
	// lit so a reset does not fade in, full visibility, unknown coverage.
	namespace RF = RenderGraph::Frame;
	const float unitSH = std::sqrt(4.0f * std::numbers::pi_v<float>);
	const RF::Birth allBitsLit = RF::Birth::Fill([](std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t a_rows, std::uint32_t a_depth,
													 std::uint32_t a_rowPitch, std::byte* a_texels) {
		std::memset(a_texels, 0xFF, static_cast<std::size_t>(a_rowPitch) * a_rows * a_depth);
		return true;
	});
	struct VolumeInfo
	{
		std::string_view id;
		DXGI_FORMAT format;
		RF::Birth birth;
		bool published;
	};
	// In UpdateProbesCS's UAV order.
	const std::array<VolumeInfo, kVolumes> volumes{ {
		{ kProbeArrayId, DXGI_FORMAT_R16G16B16A16_FLOAT, RF::Birth::Value({ unitSH, 0.0f, 0.0f, 0.0f }), true },
		{ "Skylighting::AccumFramesArray", DXGI_FORMAT_R8_UINT, RF::Birth::Zero(), false },
		{ "Skylighting::ShadowBitmask", DXGI_FORMAT_R32_UINT, allBitsLit, false },
		{ kShadowVisibilityId, DXGI_FORMAT_R8_UNORM, RF::Birth::Value({ 1.0f, 1.0f, 1.0f, 1.0f }), true },
		{ kCoverageId, DXGI_FORMAT_R8_UINT, RF::Birth::Value({ static_cast<float>(Skylighting::COVERAGE_UNKNOWN), 0.0f, 0.0f, 0.0f }), true },
	} };
	// No shader reads or writes them in an interior cell, so there each is one texel, and leaving it makes new ones in the reset state.
	const auto& resets = a_feature.resets;
	const std::array<std::uint32_t, 3> extent{ dims[0], dims[1], dims[2] };
	for (std::size_t i = 0; i < kVolumes; ++i) {
		next->volumes[i] = RF::DeclareTexture3D(
			std::string(volumes[i].id), RF::DependsOn(resets, RF::Vars::Interior()),
			[extent, format = volumes[i].format](const RF::Inputs& a_in) {
				const auto size = a_in.Get(RF::Vars::Interior()) ? std::array<std::uint32_t, 3>{ 1, 1, 1 } : extent;
				return CD3D11_TEXTURE3D_DESC(format, size[0], size[1], size[2], 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
			},
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::History, .birth = volumes[i].birth },
			[&resets](const RF::Inputs& a_in) -> std::uint64_t { return a_in.Get(resets); });
		if (volumes[i].published)
			PublishedResources::Publish(*next->volumes[i]);
	}

	PublishedResources::Publish(*next->occlusion);
	PublishedResources::Publish(*next->zenith);
	// The engine makes its shadow maps once a session and raises ShadowCascades then.
	auto* made = next.get();
	next->client = RF::DeclareClient<Imports>(
		kClientId, RF::DependsOn(RF::Vars::ShadowCascades()),
		[made](const RF::Inputs& a_in) -> std::optional<Imports> {
			if (!a_in.Get(RF::Vars::ShadowCascades()).size.width)
				return std::nullopt;
			auto imports = made->ImportsNow();
			if (!imports)
				RenderGraph::Fatal(SkylightingPasses::kName, "the engine made its shadow maps, but they could not be imported");
			return imports;
		},
		[made](const Imports& a_imports, FrameAnchors::ClientDesc& a_client) { return made->MakeClient(a_imports, a_client); });
	impl = std::move(next);
	logger::info("[ORG] Skylighting: the probe update runs on the render graph at the Prepass anchor ({}x{}x{}); its client and volumes follow the frame revisions",
		dims[0], dims[1], dims[2]);
}

bool SkylightingPasses::VolumesExist() const
{
	return IsActive() && !RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::Interior());
}

bool SkylightingPasses::ZenithReady() const
{
	// The map holds unwritten memory until a run with the clear has executed. From then on the copy is in the frame's graph too: an
	// adopted client stays in it.
	return IsActive() && impl->mapCleared;
}

const GraphResources::Texture2D* SkylightingPasses::OcclusionMap() const
{
	return impl ? impl->occlusion.get() : nullptr;
}

void SkylightingPasses::Update(const Skylighting& a_feature)
{
	if (!IsActive())
		return;
	// Until a run with the clear has executed, the map holds unwritten memory, so the update waits. Outside, the volumes come with a later
	// revision than the frame that left the interior.
	if (a_feature.sunMaskDrawn && impl->mapCleared && VolumesExist())
		impl->pending = MakeShadows(a_feature);
	// ZenithReady held when this frame's capture was taken, so the map holds it.
	impl->copyZenith = a_feature.zenithFrame;
	impl->clearOcclusion = true;
}

void SkylightingPasses::ClearFirstMap()
{
	if (IsActive() && !impl->mapCleared)
		impl->clearOcclusion = true;
}

void SkylightingPasses::QueueReset(Skylighting& a_feature)
{
	if (!IsActive())
		return;
	a_feature.resets = a_feature.resets.Get() + 1u;
	logger::info("[ORG] Skylighting: the probe volumes reset on the render graph (reset {}: new versions with the next revision)", a_feature.resets.Get());
}
