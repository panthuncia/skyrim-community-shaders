#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <ankerl/unordered_dense.h>

namespace SceneRenderer
{
	struct EntrySpaceChanges;

	/** @brief What is under an entry, from the mirror (EntryOwnership::PlanFromMirror). EntryOwnership splices it into its cut. */
	struct EntryCutPlan
	{
		struct Member
		{
			const RE::BSGeometry* geometry = nullptr;
			bool ours = false;                             // DCLF draws it in the main view
			std::int32_t object = -1;                      // -1 for none
			std::uint32_t switchBegin = 0, switchEnd = 0;  // into switchPaths: the switches above it, each with the child on its path
		};
		std::uint8_t plan = 0;  // EntryOwnership::EntryPlan
		std::vector<Member> members;
		std::vector<std::pair<const RE::NiSwitchNode*, std::int32_t>> switchPaths;
		std::vector<const RE::NiSwitchNode*> switches;
		const char* rejectReason = nullptr;  // a static string
	};

	/**
	 * @brief The entries DCLF could have whole: every tracked geometry under one is a table object or never draws into a shadow map.
	 * Immutable once published, any thread. Indices are stable while an entry is a candidate, and each change takes a session-unique
	 * version, so snapshots differ exactly where versions differ.
	 */
	struct EntrySpace
	{
		EntrySpace() = default;
		EntrySpace(const EntrySpace&) = delete;
		EntrySpace& operator=(const EntrySpace&) = delete;

		std::uint32_t generation = 0;
		// The entry nodes live while EngineReleases::Alive(publication). The snapshot holds none.
		std::uint64_t publication = 0;
		ankerl::unordered_dense::map<const RE::NiAVObject*, std::uint32_t> entries;  // to entry index
		std::vector<const RE::NiAVObject*> entryNodes;                               // null for a free index
		std::vector<std::uint32_t> entryVersion;
		std::vector<std::vector<std::uint32_t>> entryGeometries;                        // geometry indices per entry
		ankerl::unordered_dense::map<const RE::BSGeometry*, std::uint32_t> geometries;  // to geometry index
		std::vector<const RE::BSGeometry*> geometryNodes;                               // null for a free index
		std::vector<std::uint32_t> geometryEntry;                                       // kNone for a free index
		// -1 without a record.
		std::vector<std::int32_t> geometrySlot;
		// Eligibility::OwnVerdict.
		std::vector<std::uint8_t> geometryVerdicts;
		std::vector<std::shared_ptr<const EntryCutPlan>> entryPlans;
		// Null for a snapshot no table published.
		std::shared_ptr<const EntrySpaceChanges> changes;

		static constexpr std::uint32_t kNone = ~0u;
		/** @brief Includes free indices. */
		std::uint32_t Capacity() const { return static_cast<std::uint32_t>(entryNodes.size()); }
		std::uint32_t GeometryCapacity() const { return static_cast<std::uint32_t>(geometryNodes.size()); }
		std::uint32_t Count() const { return static_cast<std::uint32_t>(entries.size()); }
	};

	/** @brief The change log as one snapshot carries it. */
	struct EntrySpaceChanges
	{
		/** @brief The indices one generation wrote, ascending and unique. */
		struct Run
		{
			std::uint32_t generation = 0;
			std::vector<std::uint32_t> entries;
		};
		std::uint64_t log = 0;                         // session-unique per table, so snapshots of different tables never chain
		std::uint32_t floor = 0;                       // the runs reach a snapshot from this generation on
		std::uint32_t generation = 0;                  // the snapshot's
		std::vector<std::shared_ptr<const Run>> runs;  // oldest first, contiguous over (floor, generation]

		bool Reaches(std::uint64_t a_log, std::uint32_t a_generation) const { return a_log == log && a_generation >= floor && a_generation <= generation; }
	};

	/** @brief ChangedEntries, from the log's runs where they reach a_from, else index by index. Returns whether the log answered. */
	bool ChangedEntriesByLog(const EntrySpace* a_from, const EntrySpace& a_to, std::vector<std::uint32_t>& a_out);
	void ChangedEntriesByScan(const EntrySpace* a_from, const EntrySpace& a_to, std::vector<std::uint32_t>& a_out);
}
