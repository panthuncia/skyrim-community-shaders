#pragma once

#include "Snapshot/Retire.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <memory>
#include <vector>

namespace SceneRenderer::EngineReleases
{
	/**
	 * DCLF's engine references go through the snapshot retire queue's engine lane (Snapshot/Retire.h). The main thread's drain takes them after
	 * the update's frame jobs, once the GPU finished the newest render frame begun when they were pushed, and a worker only decrements. A last
	 * reference runs the engine's destructors, which belong on the main thread with no engine job beside them, so it goes back to the lane.
	 */

	// A scene work batch arrives here once no publication up to its node lives. These are the newest publications pushed and released, for a
	// reader that keeps only a publication's data (Alive).
	inline std::atomic<std::uint64_t> pushedThrough{ 0 };
	inline std::atomic<std::uint64_t> releasedThrough{ 0 };

	/** @brief Any thread. Gathered with other single references into shared lane entries (Snapshot::Retire::Gather). */
	inline void Push(RE::NiPointer<RE::NiRefObject>&& a_reference)
	{
		if (a_reference)
			Snapshot::Retire::Gather(std::move(a_reference));
	}

	/**
	 * @brief Any thread. For a reference held only across an engine job's span, which nothing reads afterwards (Snapshot::Retire::Release).
	 * Animated cell roots are updated every frame, and their writers' holds would otherwise put hundreds of entries a frame on the lane.
	 */
	inline void Release(RE::NiPointer<RE::NiRefObject>&& a_reference)
	{
		Snapshot::Retire::Release(std::move(a_reference));
	}

	/** @brief Any thread. */
	inline void PushReferences(std::vector<RE::NiPointer<RE::NiRefObject>>&& a_references)
	{
		struct References
		{
			std::vector<RE::NiPointer<RE::NiRefObject>> objects;
			~References() { Snapshot::Retire::ReleaseOnWorker(std::move(objects)); }
		};
		if (a_references.empty())
			return;
		auto references = std::make_shared<References>();
		references->objects = std::move(a_references);
		Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Engine, std::move(references));
	}

	/** @brief Any thread. An owner whose last release may run the engine's destructors. */
	template <class T>
	void PushOwner(std::shared_ptr<T>&& a_owner)
	{
		if (a_owner)
			Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Engine, std::move(a_owner));
	}

	/** @brief Any thread. A small owner pushed often, such as one material's reference: gathered like Push's references. */
	template <class T>
	void GatherOwner(std::shared_ptr<T>&& a_owner)
	{
		if (a_owner)
			Snapshot::Retire::Gather(std::move(a_owner));
	}

	/**
	 * @brief Any thread. A retired batch. a_stamp was the last publication that held its node. a_plain are owners of memory without engine
	 * references, which go on one entry with a_references. a_owners go in slices of kSlice, so the lane's budget can spread their destructors
	 * over updates. The first entry moves releasedThrough before it lets go of anything, and a batch's entries go in order.
	 */
	inline void PushRetired(std::uint64_t a_stamp, std::vector<RE::NiPointer<RE::NiRefObject>>&& a_references, std::vector<std::shared_ptr<void>>&& a_owners,
		std::vector<std::shared_ptr<void>>&& a_plain)
	{
		constexpr std::size_t kSlice = 64;
		/** @brief Destroyed by the engine lane's drain. */
		struct Retired
		{
			std::uint64_t stamp = 0;  // the first entry's
			std::vector<RE::NiPointer<RE::NiRefObject>> references;
			std::vector<std::shared_ptr<void>> owners, plain;

			~Retired()
			{
				std::uint64_t at = releasedThrough.load(std::memory_order_relaxed);
				while (at < stamp && !releasedThrough.compare_exchange_weak(at, stamp, std::memory_order_release, std::memory_order_relaxed)) {}
				Snapshot::Retire::ReleaseOnWorker(std::move(references), std::move(plain));
				owners.clear();
			}
		};
		std::uint64_t at = pushedThrough.load(std::memory_order_relaxed);
		while (at < a_stamp && !pushedThrough.compare_exchange_weak(at, a_stamp, std::memory_order_release, std::memory_order_relaxed)) {}
		const auto afterFrame = Snapshot::Retire::NewestFrame();
		auto entry = std::make_shared<Retired>();
		entry->stamp = a_stamp;
		entry->references = std::move(a_references);
		entry->plain = std::move(a_plain);
		std::size_t next = 0;
		do {
			const std::size_t end = std::min(a_owners.size(), next + kSlice);
			entry->owners.assign(std::make_move_iterator(a_owners.begin() + next), std::make_move_iterator(a_owners.begin() + end));
			Snapshot::Retire::Push(Snapshot::Retire::Lane::Engine, std::move(entry), afterFrame);
			entry = std::make_shared<Retired>();
			next = end;
		} while (next < a_owners.size());
	}

	/**
	 * @brief Whether no object a_publication names was released. Read in a copy group member or on the main thread: releasedThrough moves only
	 * after the update's frame jobs, on the main thread, after the copy group has ended, and no reference it covers is dropped before that.
	 */
	inline bool Alive(std::uint64_t a_publication) { return releasedThrough.load(std::memory_order_acquire) < a_publication; }
}
