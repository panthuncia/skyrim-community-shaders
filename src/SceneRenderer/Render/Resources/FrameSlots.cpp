// The main pass's captured targets, the frame data's buffers, and the names of the frame constants buffer's parts.
#include "SceneRenderer/Render/Internal.h"
#include "Deferred.h"
#include "EnginePorts/Engine.h"
#include "RenderGraph/Native/WorldPass.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Relocation/Holders.h"
#include "Snapshot/EngineReads.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "Snapshot/FrameCamera.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/RenderGraph/RenderGraph.h>
#include <Render/Runtime/IDescriptorService.h>

namespace SceneRenderer::Draws
{
	std::shared_ptr<const FrameBlockViews> FrameBlockViews::Create(rhi::Device a_device, const std::shared_ptr<org::Buffer>& a_frameConstants,
		const std::shared_ptr<org::Buffer>& a_faceBlocks, std::uint32_t a_faceStride, std::uint32_t a_faces,
		std::shared_ptr<FrameTextureTables> a_textures)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		auto service = host && org::host::Graph(*host) ? org::host::Graph(*host)->RetainDescriptorService() : nullptr;
		const std::uint32_t faces = a_faceBlocks ? std::max(a_faces, 1u) : 1u;
		if (!service || !a_frameConstants) {
			logger::error("[DCLF] frame block views: no descriptor service");
			return nullptr;
		}
		// One range, so a face's table is kFrameTableSlots consecutive slots a PushIndex range binds from its first.
		auto range = service->AllocateDescriptorSlotRange(rhi::DescriptorHeapType::CbvSrvUav, true, faces * kFrameTableSlots);
		if (range.size() != faces * kFrameTableSlots) {
			for (const auto& slot : range)
				service->RetireDescriptorSlot(slot);
			logger::error("[DCLF] frame block views: the descriptor service gave no range of {} slots", faces * kFrameTableSlots);
			return nullptr;
		}
		auto views = std::make_shared<FrameBlockViews>();
		if (::RenderGraph::Backend::IsD3D12())
			views->textures = a_textures ? std::move(a_textures) : FrameTextureTables::Create(a_device);
		views->service = std::move(service);
		views->slots = std::move(range);
		views->owner = std::make_shared<std::pair<std::shared_ptr<org::Buffer>, std::shared_ptr<org::Buffer>>>(a_frameConstants, a_faceBlocks);
		views->contiguous = true;
		views->faces = faces;
		// The views name the buffers' native resources, so the buffers never move.
		const auto constants = ::RenderGraph::Relocation::PinnedResource(*a_frameConstants).GetHandle();
		const auto faceBlocks = a_faceBlocks ? ::RenderGraph::Relocation::PinnedResource(*a_faceBlocks).GetHandle() : constants;
		bool made = true;
		for (std::uint32_t f = 0; f < faces && made; ++f)
			ForEachFrameBlock([&](bool a_pixel, std::uint32_t a_register, std::uint32_t a_block) {
				if (!made)
					return;
				const rhi::DescriptorSlot& slot = views->slots[f * kFrameTableSlots + a_block];
				const bool face = a_faceBlocks && a_register == kPerFrameVertexRegister;
				// The shared light block is half a slot.
				const std::uint64_t bytes = face ? a_faceStride : a_pixel && a_register == 3 ? kSharedLightBlockBytes : kFrameSlotBytes;
				const std::uint64_t offset = face ? std::uint64_t(f) * a_faceStride : FrameBlockOffset(a_pixel, a_register);
				const rhi::CbvDesc desc{ .byteOffset = offset, .byteSize = static_cast<std::uint32_t>(bytes) };
				if (a_device.CreateConstantBufferView(slot, face ? faceBlocks : constants, desc) != rhi::Result::Ok) {
					logger::error("[DCLF] frame block views: face {} block {} ({} bytes at {}) could not be made", f, a_block, bytes, offset);
					made = false;
				}
			});
		// Each face's record (ViewEpoch's push words name the same one).
		for (std::uint32_t f = 0; f < faces && made; ++f) {
			const rhi::CbvDesc desc{ .byteOffset = std::uint64_t(kFrameSlotRecord) * kFrameSlotBytes + std::uint64_t(f) * sizeof(DrawBindings),
				.byteSize = static_cast<std::uint32_t>(sizeof(DrawBindings)) };
			if (a_device.CreateConstantBufferView(views->slots[f * kFrameTableSlots + kFrameTableRecord], constants, desc) != rhi::Result::Ok) {
				logger::error("[DCLF] frame block views: face {}'s record ({} bytes at {}) could not be made", f, desc.byteSize, desc.byteOffset);
				made = false;
			}
		}
		if (!made || (::RenderGraph::Backend::IsD3D12() && !views->textures))
			return nullptr;
		views->indices = views->FaceIndices(0);
		return views;
	}

	std::array<std::uint32_t, kFrameBlocks> FrameBlockViews::FaceIndices(std::uint32_t a_face) const
	{
		std::array<std::uint32_t, kFrameBlocks> out{};
		const std::uint32_t first = std::min(a_face, faces - 1) * kFrameTableSlots;
		for (std::uint32_t b = 0; b < kFrameBlocks && first + b < slots.size(); ++b)
			out[b] = slots[first + b].index;
		return out;
	}

	std::shared_ptr<const FrameBlockViews> FrameBlockViews::CreateFor(rhi::Device a_device, const std::shared_ptr<org::Buffer>& a_buffer, std::span<const Block> a_blocks,
		const char* a_what)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		auto service = host && org::host::Graph(*host) ? org::host::Graph(*host)->RetainDescriptorService() : nullptr;
		if (!service || !a_buffer || a_blocks.size() > kFrameBlocks) {
			logger::error("[DCLF] {} views: no descriptor service", a_what);
			return nullptr;
		}
		auto views = std::make_shared<FrameBlockViews>();
		views->service = std::move(service);
		views->owner = a_buffer;
		// The views name the buffer's native resource, so the buffer never moves.
		const auto resource = ::RenderGraph::Relocation::PinnedResource(*a_buffer).GetHandle();
		for (std::uint32_t b = 0; b < a_blocks.size(); ++b) {
			const rhi::DescriptorSlot slot = views->service->AllocateDescriptorSlot(rhi::DescriptorHeapType::CbvSrvUav, true);
			views->slots.push_back(slot);
			const rhi::CbvDesc desc{ .byteOffset = a_blocks[b].offset, .byteSize = a_blocks[b].bytes };
			if (!slot.heap.valid() || a_device.CreateConstantBufferView(slot, resource, desc) != rhi::Result::Ok) {
				logger::error("[DCLF] {} views: the view of block {} ({} bytes at {}) could not be made", a_what, b, a_blocks[b].bytes, a_blocks[b].offset);
				return nullptr;
			}
			views->indices[b] = slot.index;
		}
		return views;
	}

	FrameBlockViews::~FrameBlockViews()
	{
		for (const auto& slot : slots)
			if (slot.heap.valid())
				service->RetireDescriptorSlotWithOwner(slot, owner);
	}

	std::string FrameConstantsPart(std::uint64_t a_offset)
	{
		const auto slot = static_cast<std::uint32_t>(a_offset / kFrameSlotBytes);
		const std::uint64_t within = a_offset % kFrameSlotBytes;
		if (slot == kFrameFogRegister)
			return within < sizeof(FrameFog) ? "frame constants VS b13 (fog)" : "frame constants VS b13 (extras frame)";
		if (slot < kConstantBufferRegisters)
			return fmt::format("frame constants VS b{}", slot);
		if (slot < 2 * kConstantBufferRegisters)
			return fmt::format("frame constants PS b{}", slot - kConstantBufferRegisters);
		if (slot == kFrameSlotSharedLight)
			return within < kSharedLightBlockBytes ? "frame constants: zero block" : "frame constants: shared light block (PS b3)";
		if (slot == kFrameSlotLighting)
			return within < sizeof(FrameLighting)                                   ? "frame constants: frame lighting" :
			       within < sizeof(FrameLighting) + sizeof(LodFadeFrame)           ? "frame constants: LOD fade frame" :
			       within < kExtrasPixelFrameOffset % kFrameSlotBytes               ? "frame constants: unused rows" :
			                                                                         "frame constants PS b13 (extras frame)";
		if (slot == kFrameSlotRecord)
			return "frame constants: frame record";
		return "frame constants: ?";
	}

	namespace
	{
		/** @brief The texture behind a target's view, as DXVK's object in guest mode. */
		template <class View>
		winrt::com_ptr<ID3D11Texture2D> TextureOf(View* a_view)
		{
			auto* view = RenderGraph::Engine::Tripwire::Unwrap(a_view);
			if (!view)
				return nullptr;
			winrt::com_ptr<ID3D11Resource> resource;
			view->GetResource(resource.put());
			return resource.try_as<ID3D11Texture2D>();
		}
	}

	Capture CaptureTargets()
	{
		RenderThreadBudget::Part budget(RenderThreadBudget::Bucket::Capture);
		Capture capture;
		// The targets come from CS's frame, never from what is bound.
		if (RenderGraph::Engine::Native::WorldPass::InRenderWorld()) {
			// The deferred pass's targets (Deferred::StartDeferred's set) and the main depth.
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto& set = Deferred::kTargets;
			for (std::uint32_t i = 0; i < set.size() && i < kColorTargets; ++i) {
				capture.targets[i] = TextureOf(renderer->GetRuntimeData().renderTargets[set[i]].RTV);
				if (capture.targets[i])
					capture.targetCount = i + 1;
			}
			capture.depth = TextureOf(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]);
		} else if (RenderGraph::Engine::Native::WorldPass::InRenderDepth()) {
			// No colour target, and the main depth.
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			capture.depth = TextureOf(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]);
		} else {
			RenderGraph::Fatal("DCLF capture", "the targets were read outside the depth pass and the world pass");
		}
		// The frame camera's eyes: rows are stored relative to the camera b12 draws with, and the previous one is the camera this render side
		// drew last, as the rows' previous transforms are.
		const auto eyes = Snapshot::FrameCamera::EyesOf(Snapshot::FrameCamera::Main());
		capture.eye = eyes.eye;
		capture.previousEye = eyes.previous;
		// The size comes from the revision the recordings name (PostRevisionInputs). The main pass draws inside the pre-resolve's first
		// depth shift window, and the Z-prepass takes the main pass's range so both rasterise alike.
		const auto range = RenderGraph::Engine::Native::WorldPass::DepthRange(true);
		capture.minDepth = range[0];
		capture.maxDepth = range[1];
		return capture;
	}

	std::vector<FrameBuffer> FrameBuffersOf()
	{
		std::vector<FrameBuffer> result;
		for (const auto& data : Extensions::RegisteredFrameData())
			result.push_back({ .textureRegister = data.textureRegister, .stride = data.stride, .elements = data.elements, .contents = data.contents });
		return result;
	}
}
