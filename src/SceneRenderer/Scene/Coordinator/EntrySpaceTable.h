#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Scene/EntrySpace.h"

#include <ORGModuleServices/Async/ReplayPool.h>

namespace SceneRenderer::Scene
{
	/**
	 * @brief The coordinator's index space for a candidate set, with a version per entry. Publish brings a pooled snapshot that no reader holds
	 * up to date where versions moved. After each publication the preparation pool catches up a spare one, so the lane has only one
	 * publication's changes to write. Coordinator thread only.
	 */
	struct EntrySpaceTable
	{
		ankerl::unordered_dense::map<const RE::NiAVObject*, std::uint32_t> index;
		std::vector<const RE::NiAVObject*> nodes;
		std::vector<std::uint32_t> version;
		std::vector<std::vector<std::uint32_t>> geometries;
		std::vector<std::uint32_t> free;
		ankerl::unordered_dense::map<const RE::BSGeometry*, std::uint32_t> geometryIndex;
		std::vector<const RE::BSGeometry*> geometryNodes;
		std::vector<std::uint32_t> geometryEntry;
		std::vector<std::int32_t> geometrySlot;
		std::vector<std::uint8_t> geometryVerdicts;
		std::vector<std::shared_ptr<const EntryCutPlan>> plans;
		std::vector<std::uint32_t> geometryFree;
		struct PoolTraits
		{
			using Payload = LogCursor;
			/** @brief A new one per dispatch, so a stale job finds it claimed and does nothing. */
			struct Spare : org::async::ReplaySpare
			{
				std::uint64_t log = 0;  // the snapshot holds this log's generation below. 0 when no run chains from it
				std::uint32_t generation = 0;
			};
			/** @brief On the preparation pool. Nothing else writes a_spare meanwhile. */
			static void CatchUp(EntrySpace& a_spare, const EntrySpace& a_source, Spare& a_state);
		};
		using Pool = org::async::ReplayPool<EntrySpace, PoolTraits>;
		// Its destructor waits for every catch-up, which reads the snapshots by address.
		Pool pool;
		// Reset invalidates it, so every reader is brought up whole.
		EventLog<std::uint32_t> log;
		std::uint64_t logId = NextLogId();
		std::uint64_t published = 0;                       // log's end at the last publication
		std::shared_ptr<const EntrySpaceChanges> changes;  // of the last publication
		std::shared_ptr<const EntrySpace> last;
		std::vector<std::uint8_t> marks;  // per index, Publish's scratch
		bool changed = true;              // an index moved since the last snapshot
		std::uint64_t entriesWritten = 0, snapshots = 0;
		std::uint64_t rowsTakenBack = 0;         // entries written again for a geometry another one let go of
		std::uint64_t poolGrowths = 0;           // snapshots the pool had to make
		std::uint64_t poolTrimmed = 0;           // let go by TrimPool
		std::vector<std::uint8_t> setKept;       // per position, Set's scratch
		std::vector<std::uint32_t> setPrevious;  // Set's scratch
		// A geometry that moved between entries in one update may be skipped by the new entry's Set, so the caller writes that one again.
		std::vector<const RE::BSGeometry*> released;
		// The candidate set's only references. Replaced roots go to retiredRoots.
		std::vector<RE::NiPointer<RE::NiAVObject>> owned;
		std::vector<RE::NiPointer<RE::NiRefObject>> retiredRoots;

		static std::uint64_t NextLogId();

		void Reset(std::uint32_t& a_versions);
		std::vector<const RE::BSGeometry*> TakeReleased()
		{
			auto taken = std::exchange(released, {});
			std::erase_if(taken, [this](const RE::BSGeometry* a_geometry) { return geometryIndex.contains(a_geometry); });
			return taken;
		}
		/** @brief Null a_dependents: not a candidate. a_geometry(geometry) gives a new geometry's object slot and own verdict. */
		template <class Geometry>
		void Set(const RE::NiAVObject* a_root, const std::vector<RE::BSGeometry*>* a_dependents, std::uint32_t& a_versions, Geometry&& a_geometry,
			std::shared_ptr<const EntryCutPlan> a_plan = {});
		std::shared_ptr<const EntrySpace> Publish(std::uint32_t& a_generation, std::uint64_t a_publication,
			const std::function<RE::NiPointer<RE::NiAVObject>(const RE::NiAVObject*)>& a_ownedRoot);
		/** @brief The last Publish's a_publication is the first not to name them. */
		std::vector<RE::NiPointer<RE::NiRefObject>> TakeRetiredRoots() { return std::exchange(retiredRoots, {}); }

		EntrySpaceTable() = default;
		EntrySpaceTable(const EntrySpaceTable&) = delete;
		EntrySpaceTable& operator=(const EntrySpaceTable&) = delete;

	private:
		static constexpr std::size_t kFreeSpares = 2;

		/** @brief 0 when the snapshot's cursor no longer reaches the log. */
		std::uint64_t Reach(const Pool::Entry& a_entry) const { return a_entry.payload.Continues(log, 0) ? a_entry.payload.position + 1 : 0; }
		void DispatchSpare(std::size_t a_published);
		/** @brief The pool grows while every snapshot is held. This frees the extras past kFreeSpares. */
		void TrimPool();
	};

	template <class Geometry>
	void EntrySpaceTable::Set(const RE::NiAVObject* a_root, const std::vector<RE::BSGeometry*>* a_dependents, std::uint32_t& a_versions, Geometry&& a_geometry,
		std::shared_ptr<const EntryCutPlan> a_plan)
	{
		const auto found = index.find(a_root);
		if (!a_dependents && found == index.end())
			return;
		std::uint32_t e;
		if (found != index.end()) {
			e = found->second;
		} else if (!free.empty()) {
			e = free.back();
			free.pop_back();
		} else {
			e = static_cast<std::uint32_t>(nodes.size());
			nodes.push_back(nullptr);
			version.push_back(0);
			geometries.emplace_back();
			plans.emplace_back();
		}
		// A geometry listed again at its position keeps its index and map entry.
		auto& list = geometries[e];
		setKept.assign(list.size(), 0);
		if (a_dependents)
			for (std::size_t k = 0, n = std::min(list.size(), a_dependents->size()); k < n; ++k)
				setKept[k] = geometryNodes[list[k]] == (*a_dependents)[k] ? 1 : 0;
		for (std::size_t k = 0; k < list.size(); ++k) {
			if (setKept[k])
				continue;
			const std::uint32_t g = list[k];
			if (const auto it = geometryIndex.find(geometryNodes[g]); it != geometryIndex.end() && it->second == g) {
				geometryIndex.erase(it);
				released.push_back(geometryNodes[g]);
			}
			geometryNodes[g] = nullptr;
			geometryEntry[g] = EntrySpace::kNone;
			geometryFree.push_back(g);
		}
		version[e] = ++a_versions;
		log.Push(e);
		changed = true;
		++entriesWritten;
		if (!a_dependents) {
			list.clear();
			plans[e].reset();
			index.erase(found);
			nodes[e] = nullptr;
			free.push_back(e);
			return;
		}
		nodes[e] = a_root;
		plans[e] = std::move(a_plan);
		index.insert_or_assign(a_root, e);
		auto& previous = setPrevious;
		previous.swap(list);
		list.clear();
		for (std::size_t k = 0; k < a_dependents->size(); ++k) {
			auto* geometry = (*a_dependents)[k];
			std::uint32_t g;
			if (k < previous.size() && setKept[k]) {
				g = previous[k];
			} else {
				if (geometryIndex.contains(geometry))
					continue;  // listed by another entry first, or by this one at another position
				if (!geometryFree.empty()) {
					g = geometryFree.back();
					geometryFree.pop_back();
				} else {
					g = static_cast<std::uint32_t>(geometryNodes.size());
					geometryNodes.push_back(nullptr);
					geometryEntry.push_back(EntrySpace::kNone);
					geometrySlot.push_back(-1);
					geometryVerdicts.push_back(0);
				}
				geometryIndex.emplace(geometry, g);
				geometryNodes[g] = geometry;
				geometryEntry[g] = e;
			}
			std::tie(geometrySlot[g], geometryVerdicts[g]) = a_geometry(geometry);
			list.push_back(g);
		}
	}
}
