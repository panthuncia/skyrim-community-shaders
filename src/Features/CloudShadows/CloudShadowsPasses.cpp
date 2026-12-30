#include "Features/CloudShadows/CloudShadowsPasses.h"

#include "Features/CloudShadows.h"
#include "Features/PhysicalSky.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"

#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
	constexpr const char* kClientId = "cs.cloud-shadows";
	constexpr std::uint32_t kFaces = 6;

	enum Entry : std::uint32_t
	{
		kClear,
		kCopy,
		kEntries,
	};
}

struct CloudShadowsPasses::Impl
{
	std::shared_ptr<RenderGraph::RunGate> gate;
	RenderGraph::Frame::DeclaredTexture2D total, occlusion;
	UINT width = 0;

	bool clearPending = false;
	bool copyPending = false;
};

namespace
{
	/** @brief Not in Impl, since its functions hold the Impl. */
	RenderGraph::Frame::DeclaredClient& CopyClient()
	{
		static RenderGraph::Frame::DeclaredClient s_client;
		return s_client;
	}

	std::array<RenderGraph::Frame::DeclaredTexture2D, CloudShadows::kMaxCloudLayers>& Layers()
	{
		static std::array<RenderGraph::Frame::DeclaredTexture2D, CloudShadows::kMaxCloudLayers> s_layers;
		return s_layers;
	}

	/** @brief A face keeps its clouds until a later frame draws it, so the cubemap is kept across frames. */
	RenderGraph::Frame::DeclaredTexture2D MakeCube(std::string a_name, const D3D11_TEXTURE2D_DESC& a_desc)
	{
		auto cube = RenderGraph::Frame::DeclareTexture2D(std::move(a_name), RenderGraph::Frame::Dependencies{}, [a_desc](const RenderGraph::Frame::Inputs&) { return a_desc; }, GraphResources::Options{ .lifetime = GraphResources::Lifetime::History, .birth = RenderGraph::Frame::Birth::Zero() });
		PublishedResources::Publish(*cube);
		return cube;
	}

	struct ClearFrame
	{
		std::shared_ptr<const RenderGraph::RunGate> gate;
		std::uint32_t edge = 0;
	};

	struct ClearBindings
	{
		std::array<org::DeclaredViewToken, kFaces> faces{};
	};

	/** @brief Empties every face of the cubemap of all clouds. The anchor builder's clear reaches one slice only. */
	class ClearPass final : public org::TypedRenderGraphPass<ClearPass, ClearFrame, ClearBindings>
	{
	public:
		ClearPass(ClearFrame a_frame, FrameAnchors::Texture a_target) :
			frame(std::move(a_frame)), target(std::move(a_target)) {}

		ClearBindings Declare(org::PassBuilder& a_builder)
		{
			ClearBindings bindings{};
			for (std::uint32_t face = 0; face < kFaces; ++face)
				bindings.faces[face] = a_builder.RenderTarget(target, org::RtvView{ UINT32_MAX, 0, face }).View();
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, frame.gate.get()); }

		ClearFrame Prepare(const ClearBindings&, const org::PassPrepareContext&) const { return frame; }

		// A kept late batch keeps its list while SkipsAtExecution's answer holds.
		static constexpr bool kRecordKeyedBySkip = true;
		// Record reads only its bindings and frame data.
		static constexpr bool kRecordOnWorker = true;

		static bool SkipsAtExecution(const ClearBindings&, const ClearFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.gate->IsOpen(a_recording.Run(), kClear);
		}

		static void Record(const ClearBindings& a_bindings, const ClearFrame& a_frame, org::PassRecordContext& a_recording)
		{
			std::array<rhi::ColorAttachment, kFaces> colours{};
			for (std::uint32_t face = 0; face < kFaces; ++face) {
				colours[face].rtv = a_recording.View(a_bindings.faces[face]);
				colours[face].resource = a_recording.Resolve(a_bindings.faces[face]).GetHandle();
				colours[face].loadOp = rhi::LoadOp::Clear;
				colours[face].storeOp = rhi::StoreOp::Store;
				colours[face].clear.type = rhi::ClearValueType::Color;
			}
			rhi::PassBeginInfo begin{};
			begin.colors = { colours.data(), kFaces };
			begin.width = begin.height = a_frame.edge;
			begin.debugName = "Cloud Shadows clear";
			auto& commands = a_recording.Commands();
			commands.BeginPass(begin);
			commands.EndPass();
		}

	private:
		ClearFrame frame;
		FrameAnchors::Texture target;
	};
}

bool CloudShadowsPasses::HasLayers()
{
	return static_cast<bool>(Layers()[0]);
}

std::string CloudShadowsPasses::PublishedLayerId(int a_layer)
{
	if (a_layer < 0 || a_layer >= CloudShadows::kMaxCloudLayers || !Layers()[a_layer])
		return {};
	return Layers()[a_layer]->Name();
}

FrameAnchors::Texture CloudShadowsPasses::ImportTotal() const
{
	return impl ? RenderGraph::AnchorPasses::TextureOf(*impl->total) : FrameAnchors::Texture{};
}

FrameAnchors::Texture CloudShadowsPasses::ImportLayer(int a_layer)
{
	if (a_layer < 0 || a_layer >= CloudShadows::kMaxCloudLayers || !Layers()[a_layer])
		return nullptr;
	return RenderGraph::AnchorPasses::TextureOf(*Layers()[a_layer]);
}

void CloudShadowsPasses::Setup(const D3D11_TEXTURE2D_DESC& a_reflections)
{
	if (!BeginSetup())
		return;
	D3D11_TEXTURE2D_DESC desc{ .Width = a_reflections.Width,
		.Height = a_reflections.Height,
		.MipLevels = 1,
		.ArraySize = a_reflections.ArraySize,
		.Format = DXGI_FORMAT_R8_UNORM,
		.SampleDesc = { .Count = 1 },
		.Usage = D3D11_USAGE_DEFAULT,
		.BindFlags = D3D11_BIND_SHADER_RESOURCE,
		.MiscFlags = a_reflections.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE };
	auto next = std::make_shared<Impl>();
	next->width = desc.Width;
	next->occlusion = MakeCube(std::string(kOcclusionId), desc);
	desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
	next->total = MakeCube(std::string(kTotalId), desc);
	// Only Physical Sky's relighting of a cloud reads one layer's shadow.
	const bool layers = globals::features::physicalSky.loaded;
	for (int layer = 0; layers && layer < CloudShadows::kMaxCloudLayers; ++layer)
		Layers()[layer] = MakeCube(fmt::format("CloudShadows::Layer[{}]", layer), desc);
	next->gate = RenderGraph::RunGate::Create("CloudShadows::Gate", kEntries);

	// The engine makes its reflection cubemap once a session.
	const UINT layerEdge = next->width;
	CopyClient() = RenderGraph::Frame::DeclareClient<std::uint32_t>(
		kClientId, RenderGraph::Frame::DependsOn(RenderGraph::Frame::Vars::ReflectionCubemap()),
		[layerEdge](const RenderGraph::Frame::Inputs& a_in) -> std::optional<std::uint32_t> {
			// Zero before the engine's targets raised it.
			const std::uint32_t edge = a_in.Get(RenderGraph::Frame::Vars::ReflectionCubemap()).size;
			return edge ? edge : layerEdge;
		},
		[next](const std::uint32_t& a_edge, FrameAnchors::ClientDesc& a_client) {
			if (a_edge != next->width)
				RenderGraph::Fatal(kName, fmt::format("the reflection cubemap is {} wide, but the cloud occlusion was made {} wide", a_edge, next->width));
			a_client.id = kClientId;
			const auto total = RenderGraph::AnchorPasses::TextureOf(*next->total);
			RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::ReflectionsPrepass, kClientId, 0, {}, next->gate);
			builder.Add("clear", FrameAnchors::PassKind::Render, [next, total]() -> std::shared_ptr<org::RenderPass> { return std::make_shared<ClearPass>(ClearFrame{ next->gate, next->width }, total); }, true);
			builder.Add(RenderGraph::AnchorPasses::Copy{ .name = "occlusion-copy", .source = total, .target = RenderGraph::AnchorPasses::TextureOf(*next->occlusion), .gate = kCopy, .slices = kFaces });
			a_client.passes = builder.TakeOrFatal(kName);
			a_client.registerResources = [next](org::RenderGraph& a_graph) { next->occlusion->Register(a_graph); };
			a_client.commit = [next](const FrameAnchors::Point&) {
				if (std::exchange(next->clearPending, false))
					next->gate->OpenDispatch(kClear, 1);
				if (std::exchange(next->copyPending, false))
					next->gate->OpenDispatch(kCopy, 1);
			};
			// The anchor runs at every cubemap render.
			a_client.active = [next] { return next->clearPending || next->copyPending; };
			return true;
		});
	impl = next;
	logger::info("[ORG] Cloud Shadows: the occlusion is copied on the render graph ({}x{}, {} layers)", desc.Width, desc.Height,
		layers ? CloudShadows::kMaxCloudLayers : 0);
}

void CloudShadowsPasses::QueueClear()
{
	if (!IsActive())
		Fatal("a clear was asked for before setup");
	impl->clearPending = true;
}

void CloudShadowsPasses::QueueOcclusionCopy()
{
	if (!IsActive())
		Fatal("an occlusion copy was asked for before setup");
	impl->copyPending = true;
}

CloudShadowsPasses::CloudShadowsPasses() = default;
CloudShadowsPasses::~CloudShadowsPasses() = default;
