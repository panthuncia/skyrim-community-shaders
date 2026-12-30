#pragma once

#include "Snapshot/Retire.h"

#include <algorithm>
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
	 * @brief Any thread. A retired batch, which no living publication can name. a_plain are owners of memory without engine references, which
	 * go on one entry with a_references. a_owners go in slices of kSlice, so the lane's budget can spread their destructors over updates.
	 */
	inline void PushRetired(std::vector<RE::NiPointer<RE::NiRefObject>>&& a_references, std::vector<std::shared_ptr<void>>&& a_owners,
		std::vector<std::shared_ptr<void>>&& a_plain)
	{
		if (a_references.empty() && a_owners.empty() && a_plain.empty())
			return;
		constexpr std::size_t kSlice = 64;
		/** @brief Destroyed by the engine lane's drain. */
		struct Retired
		{
			std::vector<RE::NiPointer<RE::NiRefObject>> references;
			std::vector<std::shared_ptr<void>> owners, plain;

			~Retired()
			{
				Snapshot::Retire::ReleaseOnWorker(std::move(references), std::move(plain));
				owners.clear();
			}
		};
		const auto afterFrame = Snapshot::Retire::NewestFrame();
		auto entry = std::make_shared<Retired>();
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
}
