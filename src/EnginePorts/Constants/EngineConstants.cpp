
#include "EnginePorts/Constants/EngineConstants.h"
#include "RenderGraph/Fatal.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameStaging.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Utils/Align.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::Constants
{
	namespace
	{
		constexpr std::uint32_t kChunkBytes = 1u << 20;
		// A shader may read each upload through a constant buffer view.
		constexpr std::uint32_t kAlignment = org::ConstantViews::kAlignment;
		// D3D11 constant buffers are whole rows.
		constexpr std::uint32_t kRowBytes = 16;
		// D3D11's 4096 constants.
		constexpr std::size_t kMaxUploadBytes = 4096 * kRowBytes;
		// The engine's constant buffer pointers, as CreateConstantBufferPools lays them out. Slot 0 of each size-class pool is never made.
		constexpr std::uint32_t kEngineBlockSlots = 146;

		ID3D11Buffer* const* EngineBlock()
		{
			static REL::Relocation<ID3D11Buffer**> block{ REL::RelocationID(524753, 411369) };
			return block.get();
		}

		/**
		* @brief Upload memory handed out front to back, one current chunk at a time. A chunk is a frame arena staging region that shaders read as a
		* ByteAddressBuffer, kept for the process. It is parked when the next request does not fit, and comes back once the GPU is done with the
		* frame's work. Any thread.
		*/
		class ConstantsRing
		{
		public:
			static ConstantsRing& Get()
			{
				// Never destroyed, because retired chunks may come back during shutdown.
				static auto* ring = new ConstantsRing;
				return *ring;
			}

			/** @brief The chunk and the offset in it. No chunk when one can't be made. */
			std::pair<RenderGraph::Staging, std::uint32_t> Allocate(std::uint32_t a_bytes)
			{
				std::scoped_lock lock(mutex);
				std::uint32_t at = Util::AlignUp(offset, kAlignment);
				if (!current || at > current->size || a_bytes > current->size - at) {
					if (current)
						parked.push_back(std::move(current));
					current = Take(a_bytes);
					if (!current)
						return {};
					at = 0;
				}
				offset = at + a_bytes;
				return { current, at };
			}

			/** @brief Releases the frame's chunks behind the work issued so far. */
			void EndFrame()
			{
				std::scoped_lock lock(mutex);
				if (current)
					parked.push_back(std::move(current));
				current = nullptr;
				offset = 0;
				auto& runtime = RenderGraphRuntime::Get();
				for (const auto& chunk : parked)
					runtime.ReleaseAfterGpu(std::shared_ptr<const void>(chunk.get(), [this, chunk](const void*) {
						std::scoped_lock free(freeMutex);
						freeChunks.push_back(chunk);
					}));
				parked.clear();
			}

		private:
			/** @brief Call with the ring's lock. */
			RenderGraph::Staging Take(std::uint32_t a_bytes)
			{
				{
					std::scoped_lock free(freeMutex);
					const auto it = std::ranges::find_if(freeChunks, [&](const auto& a_chunk) { return a_chunk->size >= a_bytes; });
					if (it != freeChunks.end()) {
						auto chunk = std::move(*it);
						freeChunks.erase(it);
						return chunk;
					}
				}
				auto made = RenderGraph::AcquireStaging("engine constants", (std::max)(kChunkBytes, a_bytes));
				if (!made->mapped || made->size < a_bytes)
					return nullptr;
				if (++count > 4 && std::has_single_bit(count))
					logger::info("[ORG] engine constants: the upload ring has {} chunks", count);
				return made;
			}

			std::mutex mutex;      // everything but the free list
			std::mutex freeMutex;  // the free list, also taken on the thread that ends ReleaseAfterGpu's owners
			std::vector<RenderGraph::Staging> freeChunks;
			std::vector<RenderGraph::Staging> parked;
			RenderGraph::Staging current;
			std::uint32_t offset = 0;
			std::uint32_t count = 0;  // chunks made
		};

		/**
		* @brief The engine's pool buffers. Each has two copies: a discard map takes the other one, so the last mapping stays readable until the
		* map after next, as DCLF's mirror expects. Runs on whichever thread drives the immediate context, under Renderer::Lock.
		*/
		class EnginePools
		{
		public:
			static EnginePools& Get()
			{
				// Never destroyed, since the engine may map during shutdown.
				static EnginePools* pools = new EnginePools;
				return *pools;
			}

			bool Map(ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, D3D11_MAPPED_SUBRESOURCE* a_out)
			{
				if (a_subresource != 0)
					return false;
				Pool* pool = Find(a_resource);
				if (!pool) {
					if (!built.load(std::memory_order_acquire) && InEngineBlock(a_resource))
						RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::EngineWork, RenderGraph::Frame::SegmentId::Count,
							"the engine mapped a pool constant buffer before the pools exist, so the map reached the native context");
					return false;
				}
				if (a_type == D3D11_MAP_WRITE_DISCARD)
					pool->current ^= 1u;
				else if (a_type != D3D11_MAP_WRITE_NO_OVERWRITE)
					RenderGraph::Fatal("engine constants", fmt::format("the engine mapped a pool constant buffer with map type {}, which CS does not answer", static_cast<int>(a_type)));
				pool->mapped = true;
				a_out->pData = pool->copies[pool->current].get();
				a_out->RowPitch = a_out->DepthPitch = pool->byteWidth;
				return true;
			}

			/** @brief Only for a map this answered, so a map made before the pools were taken over goes on to the context. */
			bool Unmap(ID3D11Resource* a_resource, UINT a_subresource)
			{
				if (a_subresource != 0)
					return false;
				Pool* pool = Find(a_resource);
				if (!pool || !pool->mapped)
					return false;
				pool->mapped = false;
				return true;
			}

		private:
			struct Pool
			{
				const void* key = nullptr;
				std::uint32_t byteWidth = 0;
				std::uint32_t current = 0;
				bool mapped = false;
				std::array<std::unique_ptr<std::byte[]>, 2> copies;
			};

			/** @brief For before the index exists. */
			static bool InEngineBlock(const ID3D11Resource* a_resource)
			{
				return a_resource && std::ranges::contains(std::span(EngineBlock(), kEngineBlockSlots), a_resource);
			}

			/** @brief Null for any other resource. The pools exist before the first frame, so the index is built once. */
			Pool* Find(const ID3D11Resource* a_resource)
			{
				if (!built.load(std::memory_order_acquire) && !Build())
					return nullptr;
				const auto it = std::ranges::lower_bound(pools, static_cast<const void*>(a_resource), {}, &Pool::key);
				return it != pools.end() && it->key == a_resource ? &*it : nullptr;
			}

			bool Build()
			{
				std::scoped_lock lock(buildMutex);
				if (built.load(std::memory_order_relaxed))
					return true;
				ID3D11Buffer* const* block = EngineBlock();
				// The instance-group buffer is the last the engine makes.
				if (!block[kEngineBlockSlots - 1])
					return false;
				std::vector<Pool> made;
				made.reserve(kEngineBlockSlots);
				for (std::uint32_t i = 0; i < kEngineBlockSlots; ++i) {
					ID3D11Buffer* buffer = block[i];
					if (!buffer)
						continue;
					D3D11_BUFFER_DESC desc{};
					buffer->GetDesc(&desc);
					if (desc.Usage != D3D11_USAGE_DYNAMIC || !desc.ByteWidth)
						RenderGraph::Fatal("engine constants", fmt::format("the engine's pool constant buffer {} is not a dynamic buffer", i));
					Pool pool;
					pool.key = buffer;
					pool.byteWidth = desc.ByteWidth;
					for (auto& copy : pool.copies)
						copy = std::make_unique<std::byte[]>(desc.ByteWidth);
					made.push_back(std::move(pool));
				}
				std::ranges::sort(made, {}, &Pool::key);
				pools = std::move(made);
				built.store(true, std::memory_order_release);
				logger::info("[ORG] engine constants: the engine's {} pool constant buffers are answered from CS memory", pools.size());
				return true;
			}

			std::mutex buildMutex;
			std::atomic<bool> built{ false };
			std::vector<Pool> pools;  // sorted by key, fixed once built
		};

		bool MapEnginePool(ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT, D3D11_MAPPED_SUBRESOURCE* a_out)
		{
			return EnginePools::Get().Map(a_resource, a_subresource, a_type, a_out);
		}

		bool UnmapEnginePool(ID3D11Resource* a_resource, UINT a_subresource) { return EnginePools::Get().Unmap(a_resource, a_subresource); }
	}

	bool Active() { return RenderGraphRuntime::Get().IsActive(); }

	Location Upload(std::span<const std::byte> a_bytes)
	{
		if (!Active() || !FrameAnchors::IsRenderOwner() || a_bytes.empty() || a_bytes.size() > kMaxUploadBytes)
			return {};
		const auto size = static_cast<std::uint32_t>(Util::AlignUp<std::size_t>(a_bytes.size(), kRowBytes));
		const auto [region, offset] = ConstantsRing::Get().Allocate(size);
		if (!region)
			RenderGraph::Fatal("engine constants", "a ring chunk could not be made");
		auto* const data = region->mapped + offset;
		std::memcpy(data, a_bytes.data(), a_bytes.size());
		std::memset(data + a_bytes.size(), 0, size - a_bytes.size());
		return { region, region->srvIndex, static_cast<std::uint32_t>(region->offset) + offset, size, region->ConstantView(offset) };
	}

	void InstallGameHooks() { Tripwire::SetMapHooks({ .map = &MapEnginePool, .unmap = &UnmapEnginePool }); }

	void EndFrame()
	{
		if (!FrameAnchors::IsRenderOwner())
			return;
		// Every execution of the frame has been submitted, so its chunks go behind the work issued by now.
		ConstantsRing::Get().EndFrame();
	}
}
