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
	* @brief Host-visible upload memory handed out front to back, one current chunk at a time.
	*
	* The engine constants' uploads go through one. A chunk is parked when the next request does not fit, since work later in the
	* same frame may still read it. EndFrame hands the frame's chunks to ReleaseAfterGpu, so a chunk comes back for reuse once the
	* work issued by then is done. Nothing waits for the GPU.
	* Chunks are kept for the process. Allocate may run on any thread; the ring locks. A ring must never be destroyed, since released
	* chunks come back to it from ReleaseAfterGpu's service, also during shutdown.
	*/
	class UploadRing
	{
	public:
		/** @brief One chunk. A client derives from it to keep its own views of the memory. */
		struct Chunk
		{
			virtual ~Chunk() = default;

			std::byte* data = nullptr;  // mapped for the chunk's life
			std::uint32_t size = 0;
		};

		/** @brief Makes a chunk of at least a_bytes. Null when it cannot. Called with the ring's lock, so it must not use the ring. */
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

		/** @brief a_bytes from the current chunk, or from the next one when it does not fit. Nullopt when no chunk can be made. */
		std::optional<Allocation> Allocate(std::uint32_t a_bytes);

		/** @brief After Present: releases every chunk the frame used behind the work issued so far. The next Allocate takes another. */
		void EndFrame();

	private:
		/** @brief A free chunk of at least a_bytes, or a new one. Null when none can be made. Call with the ring's lock. */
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
