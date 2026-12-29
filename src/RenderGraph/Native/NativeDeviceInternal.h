#pragma once

// What the NativeDevice*.cpp files share. Only they include it.

#include "RenderGraph/Native/Native.h"

#include <OpenRenderGraph/Runtime.h>

#include <mutex>
#include <set>
// Members named like D3D11's would hide the locals that copy them.
#pragma warning(disable: 4458)

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include <rhi_helpers.h>
#include <rhi_memcheck.h>

#include <d3d11_1.h>
#include <functional>

#include "Aftermath.h"
#include "EnginePorts/Skeleton/SkeletonSites.h"
#include "EnginePorts/Tripwire/EngineDevice.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/NativePresenter.h"
#include "Features/Upscaling/Streamline.h"
#include "Globals.h"
#include "RenderGraph/Backend.h"
#include "RenderGraph/BuildManager.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/DxgiFormats.h"
#include "RenderGraph/ExternalWork.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/BoundaryCheck.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchorsHost.h"
#include "RenderGraph/GpuTimingSource.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ImageImport.h"
#include "RenderGraph/ImageRegistry.h"
#include "RenderGraph/Native/D3D12Device.h"
#include "RenderGraph/Native/NativeInterop.h"
#include "RenderGraph/PipelineCache.h"
#include "RenderGraph/Relocation/Holders.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/TextureShape.h"
#include "Utils/Align.h"
#include "Utils/FrameTiming.h"
#include "Utils/Logging.h"
#include "Utils/Switches.h"
#include <ORGModuleServices/Presenter.h>

#include <OpenRenderGraph/DeviceMemory.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/CommandListPool.h>
#include <Render/Runtime/IUploadService.h>
#include <Render/Runtime/WaitOrder.h>

#if defined(CS_ORG_HAS_D3D12)
#	include <d3d12.h>
#endif

#include <Resources/ExternalTextureResource.h>
#include <Resources/PixelBuffer.h>
#include <Resources/Relocation.h>
#include <Resources/TextureDescription.h>
#include <Resources/VersionedTexture.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <mutex>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace RenderGraph::Engine::Native
{
	namespace detail
	{
		bool OnD3D12();

		struct SubresourceLayout
		{
			uint64_t offset = 0;
			uint32_t rowPitch = 0;
			uint32_t depthPitch = 0;
			// Depth-stencil staging keeps the GPU's separate planes at these offsets. The CPU sees D3D11's interleaved texels at offset.
			uint64_t depthOffset = 0, stencilOffset = 0;
			uint32_t depthRowPitch = 0, stencilRowPitch = 0;
		};

		/** @brief A texture's shape. Rows and row bytes count blocks for compressed formats. */
		struct Shape
		{
			D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_TEXTURE2D;
			rhi::Format format = rhi::Format::Unknown;
			uint32_t width = 1, height = 1, depth = 1, mips = 1, layers = 1;
			bool blocks = false;
			uint32_t blockBytes = 4;
			// The aspect a buffer copy takes is depth for depth-stencil formats.
			VkImageAspectFlags aspects = VK_IMAGE_ASPECT_COLOR_BIT;
			VkImageAspectFlags copyAspect = VK_IMAGE_ASPECT_COLOR_BIT;
			// Differs from format only for a D3D12 typeless depth image, whose views take its depth format.
			rhi::Format viewFormat = rhi::Format::Unknown;

			uint32_t Width(uint32_t a_mip) const { return (std::max)(width >> a_mip, 1u); }
			uint32_t Height(uint32_t a_mip) const { return (std::max)(height >> a_mip, 1u); }
			uint32_t Depth(uint32_t a_mip) const { return (std::max)(depth >> a_mip, 1u); }
			uint32_t Subresources() const { return mips * layers; }
			uint32_t BlockSize() const { return blocks ? 4u : 1u; }
			uint32_t Rows(uint32_t a_height) const { return (a_height + BlockSize() - 1) / BlockSize(); }
			uint32_t RowBytes(uint32_t a_width) const { return (a_width + BlockSize() - 1) / BlockSize() * blockBytes; }
		};

		struct NativeResource : std::enable_shared_from_this<NativeResource>
		{
			enum class Kind : uint8_t
			{
				Buffer,
				Image,    // DEFAULT, IMMUTABLE or DYNAMIC
				Staging,  // a buffer laid out by subresource
				Shell,    // no storage, read through its window
			};
			/** @brief Who keeps an image's state: the importing graph, ORG, or nobody (made with contents, only read, always in shader-read). */
			enum class Ownership : uint8_t
			{
				Host,
				Tracked,
				Exempt,
			};
			Kind kind = Kind::Buffer;
			Ownership ownership = Ownership::Host;
			// Before resource, so that the import below is destroyed first.
			std::shared_ptr<org::PixelBuffer> graphOwned;
			rhi::ResourcePtr resource;
			std::string name;
			std::string debugName;                      // under the registry's lock
			std::atomic<uint64_t> committedBytes{ 0 };  // 0 for a placed image; set once its shape is
			std::uint64_t nativeBuffer = 0;             // VkBuffer or ID3D12Resource*
			VkDeviceSize offset = 0;                    // a packed D3D12 buffer shares its resource
			VkDeviceAddress address = 0;                // 0 when the buffer has none
			VkBufferUsageFlags usage = 0;
			uint64_t size = 0;
			bool hostVisible = false;
			bool readback = false;
			// An upload buffer's mapping (MapForLife), which ends with the resource.
			std::atomic<void*> lifeMapping{ nullptr };
			// The graph has imported the buffer, so the CPU waits for graph work before touching its memory.
			std::atomic<bool> graphShared{ false };
			D3D11_BUFFER_DESC bufferDesc{};
			NativeImageInfo image{};
			Shape shape;
			std::vector<SubresourceLayout> layout;
			// A DYNAMIC texture's CPU side. Map writes it and Unmap copies it into the image.
			std::shared_ptr<NativeResource> upload;
			// Map waits only for the last immediate work that used this resource.
			std::atomic<uint64_t> lastUse{ 0 };
			// A GPU copy wrote the depth-stencil planes since Map last rebuilt the CPU texels.
			std::atomic<bool> planesNewer{ false };
			bool planeFloat = false;
			// A UAV twin that GenerateMips builds the chain in, made on first use.
			std::shared_ptr<NativeResource> mipScratch;
			std::mutex windowLock;
			winrt::com_ptr<ID3D11ShaderResourceView> window;
			bool streamEnabled = false;
			// Read by the undeclared-access check.
			UINT bindFlags = 0;
			D3D11_USAGE d3dUsage = D3D11_USAGE_DEFAULT;
			D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
			bool initialData = false;
			std::atomic<bool> written{ false };
			const uint64_t serial;
			// The immediate context moves the texture out of shader-read and back around its own work.
			std::atomic<bool> restsShaderRead{ false };
			// The Creations value its first contents are in at.
			uint64_t readyValue = 0;
			std::atomic<bool> promoted{ false };
			std::mutex graphLock;
			std::shared_ptr<org::ExternalTextureResource> exemptResource;
			// Under graphLock: the same image for readers whose view has another format.
			std::vector<std::pair<rhi::Format, std::shared_ptr<org::ExternalTextureResource>>> exemptFormats;
			// A static vertex or index buffer (WrapGeometry), and under graphLock its range.
			std::shared_ptr<org::RangeItem> geometry;
			std::shared_ptr<const org::Range> described;

			NativeResource();
			~NativeResource();
			NativeResource(const NativeResource&) = delete;
			NativeResource& operator=(const NativeResource&) = delete;

			/**
			 * @brief Points the record at the new image after an ORG relocation. Returns the old import, which the caller releases once no
			 * work can use it.
			 */
			rhi::ResourcePtr Rebind(rhi::ResourcePtr a_next, const NativeImageInfo& a_image);
		};

		/** @brief The live NativeResource records, so DescribeResource can tell them from other owners. */
		struct Registry
		{
			std::mutex lock;
			std::unordered_set<const void*> live;
		};

		Registry& GetRegistry();
		void NoteOwnedImage(NativeResource& a_record);

		void BeginLabel(rhi::CommandList& a_list, const std::string& a_label);
		void EndLabel(rhi::CommandList& a_list);

		/** @brief Names a list as an upload for memcheck: it writes first contents, or declares no accesses. */
		inline void AnnotateUpload(rhi::CommandList& a_list, const std::string& a_label)
		{
			const auto* memcheck = rhi::memcheck::Active();
			if (!memcheck)
				return;
			auto annotation = std::make_shared<rhi::memcheck::ListAnnotation>();
			annotation->kind = rhi::memcheck::ListKind::Upload;
			annotation->label = a_label;
			memcheck->annotate(a_list, std::move(annotation));
		}

		/**
		 * @brief Submits native work outside the graphs, one operation at a time in call order, through ORG's external client. Each slot
		 * has its own descriptors and keeps what its work reads until the GPU is done.
		 */
		class Immediate
		{
		public:
			/** @brief One per clear in an operation: D3D12 reads a UAV clear's descriptor at execution. */
			static constexpr uint32_t kUavsPerSlot = 16;

			/** @brief RTV and DSV are read at record time, so a slot needs one of each. */
			struct Descriptors
			{
				rhi::DescriptorSlot rtv, dsv, uavShaderVisible, uavCpu;
			};

			struct Work
			{
				std::span<const ::RenderGraph::ExternalWork::Access> accesses;  // graph resources, moved through the ledger
				std::span<NativeResource* const> untracked;                     // records outside the ledgers; exempt images among them leave shader-read for the work
				std::span<NativeResource* const> used;                          // a CPU access to one of these waits for the work
				std::span<const rhi::TimelinePoint> waits;
				std::span<const rhi::TimelinePoint> signals;
				bool bindHeaps = true;  // false for commands that start with nothing bound
			};

			bool Init(rhi::Device a_device)
			{
				const auto heapOf = [&](rhi::DescriptorHeapType a_type, uint32_t a_capacity, bool a_shaderVisible, const char* a_name, rhi::DescriptorHeapPtr& a_out) {
					return a_device.CreateDescriptorHeap(rhi::DescriptorHeapDesc{ a_type, a_capacity, a_shaderVisible, a_name }, a_out) == rhi::Result::Ok && a_out;
				};
				const auto heap = [&](rhi::DescriptorHeapType a_type, bool a_shaderVisible, const char* a_name, rhi::DescriptorHeapPtr& a_out) {
					return heapOf(a_type, kSlots, a_shaderVisible, a_name, a_out);
				};
				const bool ok = heap(rhi::DescriptorHeapType::RTV, false, "CS native immediate RTVs", rtvHeap) &&
				                heap(rhi::DescriptorHeapType::DSV, false, "CS native immediate DSVs", dsvHeap) &&
				                heapOf(rhi::DescriptorHeapType::CbvSrvUav, kSlots * kUavsPerSlot, true, "CS native immediate UAVs", uavHeap) &&
				                heapOf(rhi::DescriptorHeapType::CbvSrvUav, kSlots * kUavsPerSlot, false, "CS native immediate UAVs (CPU)", uavCpuHeap);
				return ok && a_device.CreateTimeline(timeline, 0, "CS native immediate context") == rhi::Result::Ok && timeline;
			}

			/** @brief Returns the work's value on the context's timeline, or 0 after the client's shutdown. */
			uint64_t Run(const std::string& a_label, const Work& a_work, const std::function<void(rhi::CommandList&, const Descriptors&)>& a_record,
				std::vector<std::shared_ptr<const void>> a_keep)
			{
				// Before the lock, since committing can run CS code that re-enters Run.
				::FrameAnchors::BeforeGpuWork("native context");
				// Before the lock too: a pass recorded here may use the context.
				RenderGraphRuntime::Get().DrainSubmissions(a_label.c_str());
				std::lock_guard guard(lock);
				const uint32_t index = AcquireSlotLocked();
				auto& slot = slots[index];
				const Descriptors descriptors = DescriptorsOf(index);
				// The client submits on this queue too, so the lock keeps these signals in order.
				std::vector<rhi::TimelinePoint> signals(a_work.signals.begin(), a_work.signals.end());
				signals.push_back({ timeline->GetHandle(), value + 1 });
				const bool submitted = ::RenderGraph::ExternalWork::Submit(
					a_label, a_work.accesses,
					[&](rhi::CommandList& a_list) {
						if (a_work.accesses.empty())
							AnnotateUpload(a_list, a_label);
						BeginLabel(a_list, a_label);
						if (a_work.bindHeaps)
							BindHeaps(a_list);
						LeaveShaderRead(a_list, a_work.untracked, false);
						a_record(a_list, descriptors);
						LeaveShaderRead(a_list, a_work.untracked, true);
						EndLabel(a_list);
					},
					{}, signals, a_work.waits);
				if (!submitted)
					return 0;
				slot.value = ++value;
				slot.keep = std::move(a_keep);
				for (auto* used : a_work.used)
					if (used)
						used->lastUse.store(value, std::memory_order_release);
				return value;
			}

			/** @brief Work that records its own barriers and touches no graph-tracked image. */
			uint64_t RunUntracked(const std::string& a_label, const std::function<void(rhi::CommandList&, const Descriptors&)>& a_record,
				std::vector<std::shared_ptr<const void>> a_keep, std::span<NativeResource* const> a_used)
			{
				Work work;
				work.untracked = a_used;
				work.used = a_used;
				return Run(a_label, work, a_record, std::move(a_keep));
			}

			bool Done(uint64_t a_value) { return !a_value || timeline->GetCompletedValue() >= a_value; }

			/** @brief Releases what finished work kept. Few operations run in a settled scene, so a slot may not be reused for a long time. */
			void ReleaseDone()
			{
				std::lock_guard guard(lock);
				ReleaseDoneLocked();
			}

			bool Wait(uint64_t a_value)
			{
				if (Done(a_value))
					return true;
				org::runtime::NoteLateWait("the GPU (the native context's work)");
				return timeline->HostWait(a_value) == rhi::Result::Ok;
			}

		private:
			static constexpr uint32_t kSlots = 64;

			struct Slot
			{
				uint64_t value = 0;
				std::vector<std::shared_ptr<const void>> keep;
			};

			/** @brief Call with the lock. */
			void ReleaseDoneLocked()
			{
				if (!timeline)
					return;
				const uint64_t completed = timeline->GetCompletedValue();
				std::vector<std::shared_ptr<const void>> done;
				for (auto& slot : slots)
					if (slot.value && slot.value <= completed && !slot.keep.empty()) {
						std::move(slot.keep.begin(), slot.keep.end(), std::back_inserter(done));
						slot.keep.clear();
					}
				// Destroyed on the runtime's deleter thread, since driver frees are slow.
				if (!done.empty()) {
					if (auto* runtime = org::Runtime::Current())
						runtime->DestroyDetached(std::make_shared<std::vector<std::shared_ptr<const void>>>(std::move(done)), "native immediate");
				}
			}

			/** @brief Waits until the GPU is done with the next slot. Call with the lock. */
			uint32_t AcquireSlotLocked()
			{
				ReleaseDoneLocked();
				const uint32_t index = static_cast<uint32_t>(next++ % kSlots);
				auto& slot = slots[index];
				if (slot.value)
					(void)Wait(slot.value);
				slot.keep.clear();
				return index;
			}

			Descriptors DescriptorsOf(uint32_t a_index) const
			{
				Descriptors descriptors{};
				if (rtvHeap) {
					descriptors.rtv = { rtvHeap->GetHandle(), a_index };
					descriptors.dsv = { dsvHeap->GetHandle(), a_index };
					descriptors.uavShaderVisible = { uavHeap->GetHandle(), a_index * kUavsPerSlot };
					descriptors.uavCpu = { uavCpuHeap->GetHandle(), a_index * kUavsPerSlot };
				}
				return descriptors;
			}

			void BindHeaps(rhi::CommandList& a_list) const
			{
				if (uavHeap)
					a_list.SetDescriptorHeaps(uavHeap->GetHandle(), std::nullopt);
			}

			/** @brief Moves exempt images from shader-read to Common, or back. */
			static void LeaveShaderRead(rhi::CommandList& a_list, std::span<NativeResource* const> a_used, bool a_back)
			{
				std::array<rhi::TextureBarrier, 4> barriers{};
				uint32_t count = 0;
				for (auto* used : a_used) {
					if (!used || used->kind != NativeResource::Kind::Image || !used->resource || !used->restsShaderRead.load(std::memory_order_acquire))
						continue;
					if (count == barriers.size())
						::RenderGraph::Fatal("native context", "an operation names more than 4 images that rest in shader-read");
					auto& barrier = barriers[count++];
					barrier.texture = used->resource->GetHandle();
					barrier.range = { 0, used->shape.mips, 0, used->shape.layers, 0, 1 };
					barrier.beforeSync = barrier.afterSync = rhi::ResourceSyncState::All;
					barrier.beforeAccess = a_back ? rhi::ResourceAccessType::Common : rhi::ResourceAccessType::ShaderResource;
					barrier.afterAccess = a_back ? rhi::ResourceAccessType::ShaderResource : rhi::ResourceAccessType::Common;
					barrier.beforeLayout = a_back ? rhi::ResourceLayout::Common : rhi::ResourceLayout::ShaderResource;
					barrier.afterLayout = a_back ? rhi::ResourceLayout::ShaderResource : rhi::ResourceLayout::Common;
				}
				if (count)
					a_list.Barriers({ { barriers.data(), count }, {}, {} });
			}

			std::mutex lock;
			rhi::DescriptorHeapPtr rtvHeap, dsvHeap, uavHeap, uavCpuHeap;
			std::array<Slot, kSlots> slots;
			uint64_t next = 0;
			rhi::TimelinePtr timeline;
			uint64_t value = 0;
		};

		/**
		 * @brief Submits the first contents of textures and buffers that no ledger follows. Any thread may make one, also an engine job
		 * that the snapshot waits for while the queue waits for that snapshot. So this never waits for the GPU or for a lock another
		 * submission holds. Later work on the graphics queue follows the contents; another queue's reader must first see it Done.
		 */
		class Creations
		{
		public:
			bool Init(rhi::Device a_device, rhi::Queue a_queue);

			/** @brief a_clears: the work uses the descriptors. Returns the value the contents are in at, or 0 on failure. */
			uint64_t Submit(const std::string& a_label, bool a_clears, const std::function<void(rhi::CommandList&, const Immediate::Descriptors&)>& a_record,
				std::vector<std::shared_ptr<const void>> a_keep);

			bool Done(uint64_t a_value) { return !a_value || timeline->GetCompletedValue() >= a_value; }
			/** @brief For a thread that hands the resource to a graph, never for one that makes it. */
			bool Wait(uint64_t a_value);
			void ReleaseDone();

		private:
			struct ClearHeaps
			{
				rhi::DescriptorHeapPtr rtv, dsv, uav, uavCpu;
			};

			struct Submitted
			{
				uint64_t value = 0;
				org::CommandListPair list;
				std::unique_ptr<ClearHeaps> heaps;
				std::vector<std::shared_ptr<const void>> keep;
			};

			std::unique_ptr<ClearHeaps> TakeHeaps();

			rhi::Device device;
			rhi::Queue queue;
			rhi::TimelinePtr timeline;
			std::unique_ptr<org::CommandListPool> lists;
			// Held for the queue's submission, so that values rise in its order. Never hold it around a wait or another lock.
			std::mutex lock;
			uint64_t value = 0;
			std::deque<Submitted> submitted;
			std::vector<std::unique_ptr<ClearHeaps>> freeHeaps;
		};

		void LogOnce(std::atomic<bool>& a_logged, std::string_view a_name, std::string_view a_why);
		DXGI_FORMAT ResolveTypeless(DXGI_FORMAT a_format, UINT a_bindFlags);
		uint32_t StencilTexelBytes(const Shape& a_shape);

		struct TextureRequest : ::RenderGraph::TextureShape
		{
			const D3D11_SUBRESOURCE_DATA* data = nullptr;
			std::string name;
			// Only the back buffer: graph-owned before RenderGraphRuntime::Initialize.
			bool beforeGraph = false;
		};

		void NoteRequest(NativeResource& a_record, const TextureRequest& a_request);

		/** @brief How a texture made without contents is zeroed, as DXVK and D3D11 drivers do. */
		enum class ZeroWay : uint8_t
		{
			Depth,
			Color,
			Unordered,
			Copy,  // from the zero buffer, for textures no view can clear
		};

		struct ZeroWork
		{
			ZeroWay way = ZeroWay::Copy;
			std::shared_ptr<NativeResource> source;
			std::vector<rhi::BufferTextureCopyFootprint> copies;
			uint64_t bytes = 0;
		};

		/** @brief The texture rests in Common before and after. a_texture is the ledger's handle for a tracked texture. */
		void RecordZero(rhi::CommandList& a_list, const Immediate::Descriptors& a_descriptors, NativeResource& a_record, const rhi::Resource& a_texture,
			const ZeroWork& a_work, rhi::ResourceAccessType a_restAccess, rhi::ResourceSyncState a_restSync);

		struct PresentationState
		{
			std::uint64_t serial = 0;  // the request the swap chain was made for, 0 at startup
			std::uint32_t format = 0;  // rhi::Format of the images
			bool hdr10 = false;
			bool presentationLayer = false;
			bool vsync = false;  // with a presentation layer, the vsync it was made for
		};

		struct NativeStateDevice
		{
			std::shared_ptr<rhi::DevicePtr> device;
			rhi::Queue graphics;
			Immediate immediate;
			Creations creations;
			// GenerateMips' programs for 2D, and for arrays and cubes.
			std::shared_ptr<const ComputeProgram> mips2D, mipsArray;
			// Made with the device for the external client. RenderGraphRuntime::Initialize takes it.
			std::shared_ptr<org::Runtime> graphRuntime;
		};

		struct NativeStatePresentation
		{
			/** @brief The swap chain and its present slots, latency wait, mode changes and lost device. Every call under presentLock. */
			std::unique_ptr<org::services::Presenter> presenter;
			HWND window = nullptr;
			// kFRAMEBUFFER's format, the same as the swap chain images'.
			DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
			rhi::Format swapchainFormat = rhi::Format::R8G8B8A8_UNorm;
			// The format the game asked for when the surface had none like it, since later ResizeBuffers calls name it again.
			DXGI_FORMAT substitutedFormat = DXGI_FORMAT_UNKNOWN;
			// The engine's last ResizeBuffers. Render thread, under presentLock.
			uint32_t bufferCount = 2;
			uint32_t width = 0, height = 0;
			// The latest resize asked for. An older one still queued does nothing.
			std::atomic<uint64_t> resizesAsked = 0;
			std::atomic<uint64_t> resizesDone = 0;
			std::atomic<uint32_t> frameLatency = 2;  // set by the engine
			// What GetBuffer answers: the startup version, later the target set's field. Render thread.
			winrt::com_ptr<ID3D11Texture2D> backBuffer;

			/** @brief kFRAMEBUFFER's slot. Native makes its versions until the engine target set adopts it at Engine::Setup. */
			std::shared_ptr<org::VersionedTexture> backBufferSlot;
			// The set has adopted the slot, so a resize makes no version here. Under presentLock.
			bool setAdopted = false;
			struct PresentSource
			{
				std::shared_ptr<org::Resource> graph;
				uint32_t width = 0, height = 0;
				bool hdr10 = false;  // the frame composed it for HDR10, so only an HDR10 swap chain may show it
			};
			std::mutex presentLock;
			// Guards the published presentation and is never held for long. The submission thread replaces the swap chain under presentLock.
			std::mutex presentationLock;
			PresentationState adoptedPresentation{};
			PresentationState framePresentation{};  // render owner
			// Read again when the swap chain is remade and after outputChanged.
			std::atomic<bool> hdr10Supported = false;
			// Set by the window's thread: another monitor, or a display mode change (also Windows' HDR switch).
			std::atomic<bool> outputChanged = false;
			// A presentation layer's surface is lost. The render thread asks for the new one, since the layer's plugin goes off first.
			std::atomic<bool> layerSurfaceLost = false;
			struct Replacement
			{
				FrameGen::PresentationConfig config;
				uint64_t serial = 0;
			};
			// Under presentLock. A replacement the window could not take yet is made by the first present with a client area.
			Replacement madeFor{};
			std::optional<Replacement> waitingReplacement;
			// Under presentLock. Presenter::Remakes when hdr10Supported was last read.
			uint64_t outputReadAt = 0;
			// Under presentLock. The output refused HDR10 although it may still offer it. Without this, HDR and SDR would take turns.
			bool hdr10Refused = false;
			// The render thread queues a present once the one before has finished.
			std::atomic<uint64_t> queuedPresents = 0, donePresents = 0;
			// Each queued present's copy value on the present timeline, which the render thread paces on. 0: it copied nothing.
			static constexpr uint32_t kPacedPresents = 16;
			std::array<std::atomic<uint64_t>, kPacedPresents> pacedCopies{};
			// The number plus one of a queued present that is in its own waits, else 0. The render thread frees queued driver memory
			// only meanwhile (FreeSlice::Window::PresentWait).
			std::atomic<uint64_t> waitingPresent = 0;
			// When each queued present left its waits, in steady_clock nanoseconds.
			std::array<std::atomic<int64_t>, kPacedPresents> leftWaitingNs{};
		};

		struct NativeStateHandles
		{
			bool validation = false;

			winrt::com_ptr<IDXGIAdapter> adapter;
			ID3D11Device* deviceHandle = nullptr;  // the engine holds it for the process
			winrt::com_ptr<IDXGIDevice1> dxgiDevice;
		};

		struct NativeStateResources
		{
			std::atomic<bool> loggedCpuAccess = false, loggedFormat = false, loggedCreate = false, loggedUpload = false, loggedMultisample = false;

			std::mutex zeroLock;
			std::shared_ptr<NativeResource> zeroSource;
			struct ZeroCounts
			{
				std::atomic<uint64_t> textures{ 0 }, bytes{ 0 }, copies{ 0 };
				std::array<std::atomic<uint64_t>, 4> ways{};  // by ZeroWay
			} zeroCounts;
		};

		struct NativeStatePresentStats
		{
			/** @brief Read and reset by LogPresentStats. */
			struct PresentStepStats
			{
				uint64_t count = 0;
				double totalMs = 0.0, maxMs = 0.0;
				void Add(std::chrono::steady_clock::duration a_duration)
				{
					const double ms = std::chrono::duration<double, std::milli>(a_duration).count();
					++count;
					totalMs += ms;
					maxMs = (std::max)(maxMs, ms);
				}
				std::string Take()
				{
					const auto text = fmt::format("{:.2f} ms (at most {:.2f})", count ? totalMs / static_cast<double>(count) : 0.0, maxMs);
					*this = {};
					return text;
				}
			};

			// Submission thread, under presentLock: the swap chain's Present call, the whole queued present, and its wait in the thread's queue.
			PresentStepStats presentCallStats, presentTaskStats, presentLagStats;
		};

		struct NativeState : NativeStateDevice, NativeStatePresentation, NativeStateHandles, NativeStateResources, NativeStatePresentStats
		{
			rhi::Device Rhi() { return device->Get(); }

			/** @brief Exempt textures rest in shader-read, tracked ones are ORG textures once the graph is up, others are BasicRHI images in Common. */
			HRESULT MakeTexture(const TextureRequest& a_request, std::shared_ptr<NativeResource>& a_out);

			/** @brief Makes a tracked texture as a persistent PixelBuffer. False when ORG can't make it as asked; the caller falls back to BasicRHI. */
			bool MakeGraphOwned(const TextureRequest& a_request, DXGI_FORMAT a_dxgiFormat, rhi::Format a_format, rhi::Format a_viewFormat, const rhi::FormatSupport& a_support,
				bool a_typelessDepth, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth, std::shared_ptr<NativeResource>& a_out);

			/** @brief Finishes MakeGraphOwned once the PixelBuffer has memory. */
			bool FinishGraphOwned(const std::shared_ptr<NativeResource>& a_record, const TextureRequest& a_request, DXGI_FORMAT a_dxgiFormat, rhi::Format a_format,
				rhi::Format a_viewFormat, const rhi::FormatSupport& a_support, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth);

			/** @brief Fills the description that importers read. a_resting is the layout the image rests in. */
			static bool FillImage(NativeResource& a_record, const rhi::Resource& a_resource, const TextureRequest& a_request, DXGI_FORMAT a_dxgiFormat, rhi::Format a_format,
				const rhi::FormatSupport& a_support, uint32_t mips, uint32_t layers, uint32_t depth, VkImageLayout a_resting);

			static Shape ShapeOf(const TextureRequest& a_request, DXGI_FORMAT a_dxgiFormat, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth);

			/** @brief A STAGING texture or DYNAMIC upload side, as a buffer with 512-byte subresource offsets and 256-byte rows. */
			HRESULT MakeStaging(const TextureRequest& a_request, bool a_upload, std::shared_ptr<NativeResource>& a_out);

			static void WriteSubresource(std::byte* a_base, const SubresourceLayout& a_entry, const Shape& a_shape, uint32_t a_mip, const D3D11_SUBRESOURCE_DATA& a_data);

			bool MakeBufferResource(NativeResource& a_record, uint64_t a_size, rhi::HeapType a_heap, bool a_unorderedAccess);

			/**
			 * @brief Places a small buffer with contents in ORG's allocator blocks, since a committed one costs a device memory allocation.
			 * ORG reuses a freed range at once, so the handle's last reference parks it until the GPU finishes the work made up to the
			 * frame's end. False when it isn't placed; the caller then makes a committed buffer.
			 */
			bool MakePlacedBuffer(NativeResource& a_record, const rhi::ResourceDesc& a_desc);
			/** @brief The same for a small exempt image. */
			bool MakePlacedImage(NativeResource& a_record, const rhi::ResourceDesc& a_desc);

			static bool DescribeBuffer(NativeResource& a_record, const rhi::Resource& a_buffer);

			void LoadMipPrograms();

			/** @brief GenerateMips' UAV scratch texture, resting in Common. Null when it cannot be made. */
			std::shared_ptr<NativeResource> MakeMipScratch(const NativeResource& a_image, rhi::Format a_format);

			/** @brief A device buffer for one copy. */
			std::shared_ptr<NativeResource> MakeBounce(uint64_t a_size);

			/** @brief An upload buffer for one operation. */
			std::shared_ptr<NativeResource> MakeUpload(uint64_t a_size);

			/** @brief One subresource of the initial data, in D3D11's mip-then-slice order. */
			struct InitialCopy
			{
				uint32_t mip, slice;
				rhi::CopyableFootprint footprint;
			};

			/** @brief a_upload stays null without data. False when the data cannot be staged. */
			bool StageInitialData(rhi::ResourceHandle a_texture, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers,
				uint32_t a_depth, std::shared_ptr<rhi::ResourcePtr>& a_upload, std::vector<InitialCopy>& a_copies, rhi::TextureSubresourceRange& a_all);

			static void RecordInitialize(rhi::CommandList& a_list, rhi::ResourceHandle a_texture, const rhi::TextureSubresourceRange& a_all,
				const rhi::ResourcePtr& a_upload, const std::vector<InitialCopy>& a_copies, rhi::ResourceLayout a_layout, rhi::ResourceAccessType a_access);

			/** @brief Writes the initial data and moves the image into Common, where the graphs and the context expect it. Sets readyValue. */
			bool Initialize(NativeResource& a_record, const rhi::Resource& a_texture, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips,
				uint32_t a_layers, uint32_t a_depth);

			/**
			 * @brief A tracked texture's first contents. The render thread's data go through the graphs' upload service, ahead of the next
			 * work that can use the texture. Other threads copy at once. Without data the texture is zeroed.
			 */
			bool InitializeTracked(NativeResource& a_record, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth);

			/** @brief A larger subresource is copied in bands of rows. */
			static constexpr uint64_t kZeroBytes = uint64_t{ 4 } << 20;

			/** @brief Chooses how to zero the texture. False when its footprints or the zero buffer cannot be had. */
			bool PrepareZero(const NativeResource& a_record, rhi::ResourceHandle a_texture, ZeroWork& a_out);

			std::shared_ptr<NativeResource> ZeroSource();

			/** @brief Logged at 64 textures and each doubling after. */
			void NoteZeroed(const ZeroWork& a_work);

			/** @brief Through the graphs' upload service. False when it cannot take them. */
			bool UploadTracked(NativeResource& a_record, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth);

			/** @brief In a submission of its own, so work the calling thread makes next follows it. */
			bool CopyTracked(NativeResource& a_record, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers, uint32_t a_depth);

			/** @brief Returns the Creations value it is ready at, or 0. ImmutableTextureOf waits for it before a graph gets the texture. */
			uint64_t InitializeShaderRead(NativeResource& a_record, const TextureRequest& a_request, rhi::Format a_format, uint32_t a_mips, uint32_t a_layers,
				uint32_t a_depth);

			/** @brief Device-local without CPU access or contents, else in upload memory. */
			HRESULT MakeBuffer(const D3D11_BUFFER_DESC& a_desc, const D3D11_SUBRESOURCE_DATA* a_data, std::shared_ptr<NativeResource>& a_out);

			/** @brief kFRAMEBUFFER's next version until the engine target set adopts the slot. The first call makes the slot. Render thread. */
			bool MakeBackBuffer();

			/** @brief Its hooks time the copy for GpuTimingSource and run CS's steps around the swap chain's Present. */
			bool MakePresenter(rhi::SwapchainPtr a_swapchain, uint32_t a_width, uint32_t a_height, uint32_t a_bufferCount);

			/** @brief The device is lost or the window closed, so nothing more is shown. */
			bool Lost() const { return !presenter || presenter->Lost(); }
			/** @brief Shutdown ran, so showing nothing more is intended. */
			std::atomic<bool> windowCloses{ false };

			/** @brief The slot's current version. Empty when it has no readable description. Called by the slot's owner. */
			PresentSource CurrentSource() const;

			/** @brief GetBuffer answers a_field from now on. Render thread, at Engine::Setup, before the first frame that draws into it. */
			void AdoptBackBufferSlot(const std::shared_ptr<org::VersionedTexture>& a_slot, winrt::com_ptr<ID3D11Texture2D> a_field);

			/** @brief Waits for every queued copy before the swap chain images change. A failed wait is a lost device. */
			void WaitPresents();

			struct ResizeRequest
			{
				uint32_t count = 0, width = 0, height = 0;
				uint64_t serial = 0;
			};

			/**
			 * @brief The engine's ResizeBuffers. Render thread, under presentLock. The swap chain is resized later by the submission thread
			 * (QueueSwapchainResize). Until kFRAMEBUFFER has a version of the new size, presents copy the smaller extent.
			 */
			HRESULT Resize(uint32_t a_count, uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, ResizeRequest& a_request);

			/** @brief Render owner, outside presentLock. Resizes after the presents queued so far; a newer request supersedes it. */
			void QueueSwapchainResize(const ResizeRequest& a_request);

			/** @brief Submission thread, under presentLock. Put off while the window is minimized; a failure is fatal. */
			void ResizeSwapchain(uint32_t a_count, uint32_t a_width, uint32_t a_height);

			/** @brief Submission thread, under presentLock, after a call of the presenter. */
			void NotePresenterOutcome(org::services::Presenter::Outcome a_outcome);
			/** @brief Under presentLock, with a swap chain. */
			void ReadHdr10Support();

			/** @brief Submission thread. The queued present's own waits are over (waitingPresent). */
			void LeaveWaiting();
			/** @brief Under presentLock. */
			void PublishPresentation(uint64_t a_serial, bool a_vsync);

			/** @brief Submission thread, under presentLock: a loading screen's present must not use the swap chain in between. */
			void ReplacePresentation(const FrameGen::PresentationConfig& a_config, uint64_t a_serial);

			/**
			 * @brief The engine's Present. The render owner queues it on the submission thread. Presents before RenderGraphRuntime::Initialize
			 * and those of a thread that doesn't own rendering (a loading screen's) run on the calling thread.
			 */
			HRESULT Present(UINT a_syncInterval, UINT a_flags);

			/** @brief One more than frameLatency, so that the swap chain's own wait never blocks: PaceQueuedPresent paces first. Under presentLock. */
			bool SetSwapchainLatency();

			/**
			 * @brief Render owner: waits until the previous present has finished and the GPU has finished the one frameLatency + 1 back. The
			 * native render thread also calls it before it takes Renderer::Lock for the frame's end. a_freeSlice: run queued driver frees in
			 * the latency wait first (FreeSlice.h).
			 */
			void PaceQueuedPresent(bool a_freeSlice = false);

			/** @brief Render owner only. Queues the present after the frame's epochs. */
			HRESULT QueuePresent(UINT a_syncInterval);

			/** @brief Every ten seconds, under presentLock on the submission thread. No CPU time readout shows a present that blocks. */
			void LogPresentStats();

			/**
			 * @brief Copies a_source into the swap chain image and presents. Under presentLock. A swap chain that has to be remade takes the
			 * window's client size, which can be ahead of the engine's own resize.
			 */
			HRESULT PresentLocked(UINT a_syncInterval, const PresentSource& a_source);

			void FillDesc(DXGI_SWAP_CHAIN_DESC& a_out) const;
		};

		// Set once stage 3 made the device, never cleared.
		extern NativeState* g_device;

		/** @brief The records WrapGraphTexture made. FollowRelocations points those of moved textures at their new images. */
		struct GraphTextureRecords
		{
			std::mutex lock;
			std::vector<std::weak_ptr<NativeResource>> records;
		};

		GraphTextureRecords& GraphTextures();
		bool FollowMovedImage(NativeResource& a_record, std::vector<std::pair<std::uint64_t, std::uint64_t>>* a_rekeys = nullptr);

		HRESULT CreateTexture1D(const D3D11_TEXTURE1D_DESC& a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Texture1D** a_out);
		HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC& a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Texture2D** a_out);
		HRESULT CreateTexture3D(const D3D11_TEXTURE3D_DESC& a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Texture3D** a_out);
		HRESULT CreateBuffer(const D3D11_BUFFER_DESC& a_desc, const D3D11_SUBRESOURCE_DATA* a_data, ID3D11Buffer** a_out);
		void NameResource(const void* a_owner, const std::string& a_name);

		HRESULT CheckFormatSupport(DXGI_FORMAT a_format, UINT* a_support);
		HRESULT CheckFeatureSupport(D3D11_FEATURE a_feature, void* a_data, UINT a_size);
		std::shared_ptr<NativeResource> Resolve(const void* a_object);
		/** @brief The record behind a streamed texture's current window, or null. */
		std::shared_ptr<NativeResource> WindowOf(NativeResource& a_shell);
		HRESULT ContextMap(ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT a_flags, D3D11_MAPPED_SUBRESOURCE* a_out);
		void ContextUnmap(ID3D11Resource* a_resource, UINT a_subresource);
		void ContextUpdateSubresource(ID3D11Resource* a_resource, UINT a_subresource, const D3D11_BOX* a_box, const void* a_data, UINT a_rowPitch, UINT a_depthPitch);
		void ContextCopySubresourceRegion(ID3D11Resource* a_destination, UINT a_destinationSub, UINT a_x, UINT a_y, UINT a_z, ID3D11Resource* a_source,
			UINT a_sourceSub, const D3D11_BOX* a_box);
		void ContextCopyResource(ID3D11Resource* a_destination, ID3D11Resource* a_source);
		void ContextGenerateMips(ID3D11ShaderResourceView* a_view);
		void ContextClearRenderTargetView(ID3D11RenderTargetView* a_view, const FLOAT a_color[4]);
		void ContextClearUnorderedAccessViewUint(ID3D11UnorderedAccessView* a_view, const UINT a_values[4]);
		void ContextClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView* a_view, const FLOAT a_values[4]);
		void ContextClearDepthStencilView(ID3D11DepthStencilView* a_view, UINT a_flags, FLOAT a_depth, UINT8 a_stencil);
		void ContextEnd(ID3D11Asynchronous*);
		HRESULT ContextGetData(ID3D11Asynchronous* a_query, void* a_data, UINT a_size, UINT);
		HRESULT ContextQueryInterface(REFIID a_riid, void** a_out);

		DXGI_FORMAT BackBufferFormat(DXGI_FORMAT a_format);
		HRESULT SwapChainPresent(UINT a_syncInterval, UINT a_flags);
		HRESULT SwapChainGetBuffer(UINT a_buffer, REFIID a_riid, void** a_out);
		HRESULT SwapChainResizeBuffers(UINT a_count, UINT a_width, UINT a_height, DXGI_FORMAT a_format, UINT);
		HRESULT SwapChainGetDesc(DXGI_SWAP_CHAIN_DESC* a_out);
		HRESULT SwapChainGetContainingOutput(IDXGIOutput** a_out);
		HRESULT SwapChainGetFactory(REFIID a_riid, void** a_out);
		UINT SwapChainLastPresentCount();
	}

	using namespace detail;
}
