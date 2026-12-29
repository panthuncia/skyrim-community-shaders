#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace RenderGraph::Engine::Buffers
{
	/**
	* @brief Host-visible upload memory handed out front to back, one current chunk at a time, for the engine constants. A chunk is parked when
	* the next request does not fit, and comes back once the GPU is done with the frame's work.
	*
	* Any thread may Allocate. A ring must never be destroyed, since released chunks come back to it from ReleaseAfterGpu's service, also
	* during shutdown.
	*/
	class UploadRing
	{
	public:
		/** @brief A client derives from it to keep its own views of the memory. */
		struct Chunk
		{
			virtual ~Chunk() = default;

			std::byte* data = nullptr;  // mapped for the chunk's life
			std::uint32_t size = 0;
		};

		/** @brief At least a_bytes, or null. Called with the ring's lock, so it must not use the ring. */
		using MakeChunk = std::function<std::unique_ptr<Chunk>(std::uint32_t a_bytes)>;

		struct Desc
		{
			std::string name;
			std::uint32_t chunkBytes = 1u << 20;  // the smallest chunk made
			std::uint32_t alignment = 1;          // a power of two
			MakeChunk make;
		};

		struct Allocation
		{
			Chunk* chunk = nullptr;
			std::uint32_t offset = 0;
			std::byte* data = nullptr;  // chunk->data + offset
		};

		explicit UploadRing(Desc a_desc);
		UploadRing(const UploadRing&) = delete;
		UploadRing& operator=(const UploadRing&) = delete;

		/** @brief Nullopt when no chunk can be made. */
		std::optional<Allocation> Allocate(std::uint32_t a_bytes);

		/** @brief After Present. Releases the frame's chunks behind the work issued so far. */
		void EndFrame();

	private:
		/** @brief Call with the ring's lock. */
		Chunk* Take(std::uint32_t a_bytes);

		Desc desc;
		std::mutex mutex;      // the current chunk, the parked ones and the made ones
		std::mutex freeMutex;  // the free list, also taken by ReleaseAfterGpu's service
		std::vector<std::unique_ptr<Chunk>> chunks;
		std::vector<Chunk*> freeChunks;
		std::vector<Chunk*> parked;
		Chunk* current = nullptr;
		std::uint32_t offset = 0;
	};
}
