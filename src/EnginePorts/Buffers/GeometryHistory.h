#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

namespace org
{
	class RangeItem;
}

namespace RenderGraph::Engine::Buffers
{
	/**
	 * @brief The last Capacity events of one writer. A new event replaces the oldest, and memory is made as the first
	 * events need it, so a short session holds little.
	 * One thread writes. Read, on any thread, leaves out events the writer may be replacing meanwhile: it may copy a torn one, and then
	 * drops it. That is a formal data race, accepted for a diagnostic.
	 */
	template <class T, std::size_t Capacity>
	class EventRing
	{
		static_assert((Capacity & (Capacity - 1)) == 0);
		static_assert(std::is_trivially_copyable_v<T>, "a torn copy must be harmless to drop");

	public:
		void Push(const T& a_event)
		{
			const auto at = written.load(std::memory_order_relaxed);
			auto& chunk = chunks[(at & (Capacity - 1)) / kChunk];
			if (!chunk)
				chunk = std::make_unique_for_overwrite<Chunk>();
			(*chunk)[at % kChunk] = a_event;
			// A reader takes only what is written, so it sees the chunk.
			written.store(at + 1, std::memory_order_release);
		}

		/** @brief The events, oldest first. a_lost: how many were replaced since the start. */
		std::vector<T> Read(std::uint64_t& a_lost) const
		{
			const auto end = written.load(std::memory_order_acquire);
			std::uint64_t first = end > Capacity ? end - Capacity : 0;
			std::vector<T> read;
			read.reserve(static_cast<std::size_t>(end - first));
			for (auto i = first; i < end; ++i)
				read.push_back((*chunks[(i & (Capacity - 1)) / kChunk])[i % kChunk]);
			const auto now = written.load(std::memory_order_acquire) + 1;
			const auto safe = now > Capacity ? now - Capacity : 0;
			if (safe > first) {
				read.erase(read.begin(), read.begin() + static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(safe - first, read.size())));
				first = safe;
			}
			a_lost = first;
			return read;
		}
		/** @brief The memory made so far. */
		std::size_t Bytes() const
		{
			const auto used = std::min<std::uint64_t>(written.load(std::memory_order_acquire), Capacity);
			return static_cast<std::size_t>((used + kChunk - 1) / kChunk) * sizeof(Chunk);
		}

	private:
		static constexpr std::size_t kChunk = std::min<std::size_t>(Capacity, 4096);
		using Chunk = std::array<T, kChunk>;
		std::array<std::unique_ptr<Chunk>, Capacity / kChunk> chunks;
		std::atomic<std::uint64_t> written{ 0 };
	};

	/**
	 * @brief What happened to the static vertex and index buffers in the geometry pool: the checksum of the bytes they were made with,
	 * when they were made, and where the pool moved them. A capture checks the GPU's bytes against it.
	 */
	namespace GeometryHistory
	{
		/** @brief One place in the pool, as shaders address it. */
		struct Place
		{
			std::uint32_t view = 0, offset = 0;
		};
		struct Move
		{
			std::uint64_t contents = 0;  // RangeItem::Contents
			std::uint32_t frame = 0, batch = 0;
			Place from, to;
		};
		struct Record
		{
			std::uint64_t checksum = 0;  // Checksum of the bytes the engine gave
			std::weak_ptr<org::RangeItem> item;
			Place made, last;
			std::uint32_t bytes = 0;
			std::uint32_t frame = 0;  // when it was made
			std::uint32_t moves = 0;
			bool rewritten = false;    // a plugin has written into it since, so the checksum no longer describes it
			std::uintptr_t maker = 0;  // the code that asked for it: the caller of the engine's creator, or of the device
		};

		std::uint64_t Checksum(const void* a_data, std::size_t a_bytes);

		/** @brief Any thread. a_data are the bytes a_item was made with, a_maker an address in the code that asked for it. */
		void Created(const std::shared_ptr<org::RangeItem>& a_item, const void* a_data, std::uintptr_t a_maker);

		/** @brief The presenting thread, once a frame. Files what was created and moved since. */
		void EndFrame();

		/** @brief The presenting thread. */
		std::optional<Record> Find(std::uint64_t a_contents);

		/** @brief The live buffers of one kind (org::RangeItem::Kind), and those of them whose bytes a live one before them has too. */
		struct KindCensus
		{
			std::string kind;
			std::uint64_t buffers = 0, bytes = 0;
			std::uint64_t copies = 0, copyBytes = 0;
		};
		/** @brief The presenting thread. By size, largest first. It goes through every live buffer, so it is for a request, not for each frame. */
		std::vector<KindCensus> Census();

		/** @brief Any thread. The kept moves, oldest first. */
		std::vector<Move> Moves(std::uint64_t& a_lost);

		struct Costs
		{
			std::uint64_t created = 0, createdBytes = 0;
			double checksumMs = 0.0;  // on the loading threads, all together
			std::uint64_t frames = 0;
			double frameMs = 0.0;  // EndFrame, all frames together
			double longestFrameMs = 0.0;
			std::uint64_t records = 0, memoryBytes = 0;
			std::uint64_t movesMissed = 0;  // times the pool's own list no longer reached back far enough
		};
		/** @brief The presenting thread. */
		Costs GetCosts();
	}
}
