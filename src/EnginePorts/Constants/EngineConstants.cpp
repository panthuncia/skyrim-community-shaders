// The constants' upload ring and the engine's pool buffers. See EngineConstants.h.

#include "EnginePorts/Constants/EngineConstants.h"
#include "RenderGraph/Fatal.h"

#include "EnginePorts/Buffers/UploadRing.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameStaging.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Utils/Align.h"

#include <algorithm>
#include <array>
#include <atomic>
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

		/** @brief An upload ring chunk that shaders read as a ByteAddressBuffer: a frame arena staging region, kept for the process. */
		struct ConstantsChunk final : Buffers::UploadRing::Chunk
		{
			RenderGraph::Staging region;
		};

		std::unique_ptr<Buffers::UploadRing::Chunk> MakeConstantsChunk(std::uint32_t a_bytes)
		{
			auto chunk = std::make_unique<ConstantsChunk>();
			chunk->region = RenderGraph::AcquireStaging("engine constants", a_bytes);
			chunk->data = chunk->region->mapped;
			chunk->size = chunk->region->size;
			return chunk;
		}

		/** @brief Never destroyed, because retired chunks may come back during shutdown. */
		Buffers::UploadRing& Ring()
		{
			static auto* ring = new Buffers::UploadRing({ .name = "engine constants", .chunkBytes = kChunkBytes, .alignment = kAlignment, .make = &MakeConstantsChunk });
			return *ring;
		}

		/**
		* @brief The engine's pool buffers, answered from CS memory. Each has two copies: a discard map takes the other
		* one, so the last mapping stays readable until the map after next, as DCLF's mirror expects.
		* Runs on whichever thread drives the immediate context, under Renderer::Lock.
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
					// The native context keeps no service for the pool buffers: these maps answer every one of them.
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
				pool->written = true;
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

			/** @brief What the engine last wrote to a_buffer. Empty before its first map, during one, and for any other buffer. */
			std::span<const std::byte> LastWritten(const ID3D11Buffer* a_buffer)
			{
				const Pool* pool = a_buffer ? Find(a_buffer) : nullptr;
				if (!pool || !pool->written || pool->mapped)
					return {};
				return { pool->copies[pool->current].get(), pool->byteWidth };
			}

		private:
			/** @brief kEngineBlockSlots buffers in a list this short: a sorted array of their keys. */
			struct Pool
			{
				const void* key = nullptr;
				std::uint32_t byteWidth = 0;
				std::uint32_t current = 0;
				bool mapped = false;
				bool written = false;
				std::array<std::unique_ptr<std::byte[]>, 2> copies;
			};

			/** @brief Whether a_resource is one of the engine's pool buffers, before the index exists. */
			static bool InEngineBlock(const ID3D11Resource* a_resource)
			{
				ID3D11Buffer* const* block = EngineBlock();
				for (std::uint32_t i = 0; i < kEngineBlockSlots; ++i)
					if (block[i] && block[i] == a_resource)
						return true;
				return false;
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
					for (auto& copy : pool.copies) {
						copy = std::make_unique<std::byte[]>(desc.ByteWidth);
						std::memset(copy.get(), 0, desc.ByteWidth);
					}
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

		bool UnmapEnginePool(ID3D11Resource* a_resource, UINT a_subresource)
		{
			return EnginePools::Get().Unmap(a_resource, a_subresource);
		}
	}

	bool Active() { return RenderGraphRuntime::Get().IsActive(); }

	Location Upload(std::span<const std::byte> a_bytes)
	{
		if (!Active() || !FrameAnchors::IsRenderOwner() || a_bytes.empty() || a_bytes.size() > kMaxUploadBytes)
			return {};
		const auto size = static_cast<std::uint32_t>(Util::AlignUp<std::size_t>(a_bytes.size(), kRowBytes));
		const auto at = Ring().Allocate(size);
		if (!at)
			RenderGraph::Fatal("engine constants", "a ring chunk could not be made");
		std::memcpy(at->data, a_bytes.data(), a_bytes.size());
		std::memset(at->data + a_bytes.size(), 0, size - a_bytes.size());
		const auto& region = static_cast<ConstantsChunk*>(at->chunk)->region;
		return { region, region->srvIndex, static_cast<std::uint32_t>(region->offset) + at->offset, size, region->ConstantView(at->offset) };
	}

	std::span<const std::byte> EngineComputeRows()
	{
		// CreateConstantBufferPools keeps the compute buffer at +0x478.
		constexpr std::uint32_t kComputeSlot = 143;
		return EnginePools::Get().LastWritten(EngineBlock()[kComputeSlot]);
	}

	void InstallGameHooks()
	{
		Tripwire::SetMapHooks({ .map = &MapEnginePool, .unmap = &UnmapEnginePool });
	}

	void EndFrame()
	{
		if (!FrameAnchors::IsRenderOwner())
			return;
		// Every execution of the frame has been submitted, so its chunks go behind the work issued by now.
		Ring().EndFrame();
	}
}
