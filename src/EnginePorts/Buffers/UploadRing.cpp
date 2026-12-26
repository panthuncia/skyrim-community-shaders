// The upload ring. See UploadRing.h.

#include "EnginePorts/Buffers/UploadRing.h"

#include "RenderGraph/RenderGraphRuntime.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace RenderGraph::Engine::Buffers
{
	UploadRing::UploadRing(Desc a_desc) :
		desc(std::move(a_desc))
	{
		desc.alignment = std::bit_ceil((std::max)(desc.alignment, 1u));
	}

	std::optional<UploadRing::Allocation> UploadRing::Allocate(std::uint32_t a_bytes)
	{
		std::scoped_lock lock(mutex);
		std::uint32_t at = (offset + desc.alignment - 1) & ~(desc.alignment - 1);
		if (!current || at > current->size || a_bytes > current->size - at) {
			if (current)
				parked.push_back(std::exchange(current, nullptr));
			current = Take(a_bytes);
			if (!current)
				return std::nullopt;
			offset = 0;
			at = 0;
		}
		offset = at + a_bytes;
		return Allocation{ current, at, current->data + at };
	}

	void UploadRing::EndFrame()
	{
		std::scoped_lock lock(mutex);
		if (current)
			parked.push_back(std::exchange(current, nullptr));
		offset = 0;
		auto& runtime = RenderGraphRuntime::Get();
		for (Chunk* chunk : parked)
			runtime.ReleaseAfterGpu(std::shared_ptr<const void>(chunk, [this](const void* a_retired) {
				std::scoped_lock free(freeMutex);
				freeChunks.push_back(const_cast<Chunk*>(static_cast<const Chunk*>(a_retired)));
			}));
		parked.clear();
	}

	UploadRing::Chunk* UploadRing::Take(std::uint32_t a_bytes)
	{
		{
			std::scoped_lock free(freeMutex);
			const auto it = std::ranges::find_if(freeChunks, [&](const Chunk* a_chunk) { return a_chunk->size >= a_bytes; });
			if (it != freeChunks.end()) {
				Chunk* chunk = *it;
				freeChunks.erase(it);
				return chunk;
			}
		}
		auto made = desc.make ? desc.make((std::max)(desc.chunkBytes, a_bytes)) : nullptr;
		if (!made || !made->data || made->size < a_bytes)
			return nullptr;
		chunks.push_back(std::move(made));
		const auto count = static_cast<std::uint32_t>(chunks.size());
		if (count > 4 && std::has_single_bit(count))
			logger::info("[ORG] {}: the upload ring has {} chunks", desc.name, count);
		return chunks.back().get();
	}
}
