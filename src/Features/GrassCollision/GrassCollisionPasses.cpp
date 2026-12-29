#include "GrassCollisionPasses.h"

#include "Buffer.h"
#include "Globals.h"
#include "GrassShared/GrassFrame.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"

#include <Render/LatchBlock.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
	constexpr const char* kClientId = "cs.grass-collision";
	constexpr std::int32_t kOrder = 200;
	constexpr std::uint32_t kGroupSize = 8;
	// Cells of 8 units, so the texture covers 4096 units (NextPerFrame).
	constexpr std::uint32_t kTextureSize = 512;

	using Box = GrassCollision::BoundingBoxPacked;

	// In the latch: the per-frame values, the boxes, then the shapes.
	constexpr std::uint32_t kBoxesOffset = 256;
	static_assert(sizeof(GrassCollision::PerFrame) <= kBoxesOffset);
}

struct GrassCollisionPasses::Impl
{
	RenderGraph::Programs::Fixed<ComputeProgram> program;
	std::shared_ptr<org::LatchBlock> latch;
	std::shared_ptr<RenderGraph::RunGate> gate;
	std::uint32_t shapesOffset = 0;
	std::unique_ptr<GraphResources::StructuredBuffer> boxes, shapes;
	std::unique_ptr<GraphResources::Texture2D> collision;
	std::unique_ptr<GraphResources::Texture2D> tileMask;  // a texel per thread group
	RenderGraph::Frame::DeclaredClient client;

	struct Staged
	{
		GrassCollision::PerFrame perFrame{};
		std::vector<Box> boxes;
		std::vector<float4> shapes;
	};
	Staged staged;
	bool stagedFrame = false;  // Stage ran since the last commit
	bool opened = false;       // the last commit opened the update, whose stage is not submitted yet
	bool clears = false;       // the staged update is the one that leaves no displacement, as while the setting is off
	bool cleared = false;      // the last executed update was such a clear, so the texture needs no other

	void MakeClient(FrameAnchors::ClientDesc& a_client)
	{
		using namespace RenderGraph::AnchorPasses;
		Builder builder(FrameAnchors::Anchor::EarlyPrepass, kClientId, kOrder, latch, gate);
		// Copies whole capacities so the recording is kept, and the latched counts bound the reads.
		builder.Add(
			"copy-colliders", FrameAnchors::PassKind::Copy,
			[this] {
				return MakeLatchCopy({ { boxes->Graph(), kBoxesOffset, boxes->Count() * boxes->Stride() }, { shapes->Graph(), shapesOffset, shapes->Count() * shapes->Stride() } },
					latch, gate);
			},
			true);
		builder.Add(Dispatch{ .name = "update",
			.program = program.Get(),
			.bindings = { Bind::Srv(*boxes), Bind::Srv(*shapes), Bind::Uav(*collision), Bind::Uav(*tileMask), Bind::Latch(0) },
			.gate = 0 });
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal(kName);
		a_client.gates = { gate };
		a_client.registerResources = [this](org::RenderGraph& a_graph) {
			boxes->Register(a_graph);
			shapes->Register(a_graph);
			collision->Register(a_graph);
			tileMask->Register(a_graph);
		};
		a_client.commit = [this](const FrameAnchors::Point&) { Commit(); };
		a_client.executed = [this](const FrameAnchors::Point&) {
			if (std::exchange(opened, false)) {
				cleared = clears;
				globals::features::grassCollision.NoteUpdated();
			}
		};
		// Another client can run the anchor without a staged frame. The update then stays closed.
		a_client.active = [this] { return stagedFrame; };
	}

	void Commit()
	{
		opened = std::exchange(stagedFrame, false);
		if (!opened)
			return;
		const auto run = RenderGraph::RunGate::Current();
		latch->WriteValue(run, 0, staged.perFrame);
		if (!staged.boxes.empty())
			latch->Write(run, kBoxesOffset, std::as_bytes(std::span(staged.boxes)));
		if (!staged.shapes.empty())
			latch->Write(run, shapesOffset, std::as_bytes(std::span(staged.shapes)));
		gate->OpenDispatch(0, kTextureSize / kGroupSize, kTextureSize / kGroupSize);
	}
};

GrassCollisionPasses::GrassCollisionPasses() = default;
GrassCollisionPasses::~GrassCollisionPasses() = default;

void GrassCollisionPasses::Setup(std::uint32_t a_maxBoxes, std::uint32_t a_maxShapes)
{
	if (!BeginSetup())
		return;
	auto state = std::make_unique<Impl>();
	// Four handles and the latch's two words.
	state->program = RenderGraph::Programs::Queue("GrassCollision", ComputeProgram::Desc{ .source = "GrassCollision/CollisionUpdateCS.hlsl", .constantWords = 4 + 2 });
	const auto boxBytes = static_cast<std::uint32_t>(a_maxBoxes * sizeof(Box));
	state->shapesOffset = kBoxesOffset + ((boxBytes + 255u) & ~255u);
	const auto latchBytes = static_cast<std::uint32_t>(state->shapesOffset + a_maxShapes * sizeof(float4));
	state->latch = RenderGraph::MakeLatch("GrassCollision::Latch", latchBytes);
	state->gate = RenderGraph::RunGate::Create("GrassCollision::Gate");
	const GraphResources::Options transient{ .lifetime = GraphResources::Lifetime::Transient };
	state->boxes = std::make_unique<GraphResources::StructuredBuffer>(StructuredBufferDesc<Box>(a_maxBoxes, false), a_maxBoxes, "GrassCollision::BoundingBoxes", transient);
	state->shapes = std::make_unique<GraphResources::StructuredBuffer>(StructuredBufferDesc<float4>(a_maxShapes, false), a_maxShapes, "GrassCollision::Instances", transient);
	const auto makeTexture = [](std::uint32_t a_size, DXGI_FORMAT a_format, std::string_view a_name) {
		const D3D11_TEXTURE2D_DESC desc{ .Width = a_size, .Height = a_size, .MipLevels = 1, .ArraySize = 1, .Format = a_format, .SampleDesc = { .Count = 1 }, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
		return std::make_unique<GraphResources::Texture2D>(desc, std::string(a_name), GraphResources::Options{ .lifetime = GraphResources::Lifetime::History });
	};
	state->collision = makeTexture(kTextureSize, DXGI_FORMAT_R32G32B32A32_FLOAT, GrassShared::kCollisionGraphId);
	state->tileMask = makeTexture(kTextureSize / kGroupSize, DXGI_FORMAT_R8_UNORM, GrassShared::kCollisionTileMaskGraphId);
	PublishedResources::Publish(*state->collision);
	PublishedResources::Publish(*state->tileMask);
	impl = std::move(state);
	impl->client = RenderGraph::Frame::DeclareClient<bool>(
		kClientId, {}, [](const RenderGraph::Frame::Inputs&) -> std::optional<bool> { return true; },
		[made = impl.get()](const bool&, FrameAnchors::ClientDesc& a_client) {
			made->MakeClient(a_client);
			return true;
		});
	logger::info("[ORG] Grass Collision: the collision update runs on the render graph (EarlyPrepass anchor, {}x{}, {} latch bytes a run)",
		kTextureSize, kTextureSize, latchBytes);
}

void GrassCollisionPasses::Stage(const GrassCollision::PerFrame& a_perFrame, std::span<const Box> a_boxes, std::span<const float4> a_shapes, bool a_on)
{
	auto& state = *impl;
	// A cleared texture reads the same wherever the eye is.
	if (!a_on && state.cleared)
		return;
	state.clears = !a_on;
	auto& staged = state.staged;
	staged.perFrame = a_perFrame;
	staged.boxes.assign(a_boxes.begin(), a_boxes.end());
	staged.shapes.assign(a_shapes.begin(), a_shapes.end());
	// Without colliders the update leaves no displacement.
	if (!a_on) {
		staged.perFrame.BoundingBoxCount = 0;
		staged.boxes.clear();
		staged.shapes.clear();
	}
	// With every cell new, no cell has a past to move with the camera.
	if (!a_on || state.cleared)
		staged.perFrame.ValidMargin = { kTextureSize, kTextureSize };
	state.stagedFrame = true;
}
