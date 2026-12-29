#pragma once

// The walk's placement plans and the planned set they diff against, the movers, moving and still roots, and move events.

namespace SceneRenderer::Scene
{
	struct CoordinatorPlacements
	{
		std::shared_ptr<PlacementPlan> placementPlan, placementPlanReady;
		// The next publication carries every plan none took yet.
		std::vector<std::shared_ptr<PlacementPlan>> placementPlansHeld;
		/** @brief Keys only, since a reference dropped by a pass would be released on the lane. Making a plan copies the owners' references. */
		ankerl::unordered_dense::set<RE::BSGeometry*> moverSet;
		ankerl::unordered_dense::set<const RE::NiAVObject*> stillRoots;
		bool placementDirty = true;
		std::uint64_t plannedWorld = 0;  // the last plan's world stamp
		using PlannedKey = PlacementPlan::Key;
		/** @brief As the plans so far left it, matching FrameValues' kept set. */
		ankerl::unordered_dense::map<const void*, PlannedKey> plannedMovers;
		ankerl::unordered_dense::map<const RE::NiAVObject*, ankerl::unordered_dense::map<const void*, PlannedKey>> plannedRoots;  // node to dependents
		struct PlannedOwner
		{
			const void* geometry = nullptr;
			const RE::NiAVObject* root = nullptr;
			bool operator==(const PlannedOwner&) const = default;
		};
		ankerl::unordered_dense::map<std::uint32_t, std::vector<PlannedOwner>> plannedSlots;
		std::uint32_t plannedObjectSlots = 0, plannedBoneCapacity = 0, plannedObjectStamp = 0;
		LogCursor placementCursor;
		// Keys that may differ from the planned set. A duplicate compares equal the second time.
		std::vector<RE::BSGeometry*> placementMoversTouched;
		std::vector<const RE::NiAVObject*> placementRootsTouched;
		std::vector<std::pair<const RE::NiAVObject*, const void*>> placementDependentsTouched;
		struct PlacementDeltaStats
		{
			std::uint64_t plans = 0, resets = 0, sized = 0;
			std::uint64_t moversJoined = 0, moversChanged = 0, moversLeft = 0, rootsListed = 0, rootsLeft = 0, dependentsJoined = 0, dependentsChanged = 0,
						  dependentsLeft = 0;
			std::uint64_t moversTouched = 0, rootsTouched = 0, dependentsTouched = 0, logSlots = 0;
			std::uint64_t dirtyRoots = 0, dirtyRootsWhole = 0, rootDependentsScheduled = 0, rootDependentsListed = 0;
			std::uint64_t scans = 0, staleSlots = 0, scanChecked = 0, scanObjects = 0, scanScheduled = 0;
		} placementDeltaStats;
		std::uint32_t placementDeltaWindow = 0;
		ankerl::unordered_dense::set<const void*> mirrorMotionNodes, mirrorSkinGeometries;
		struct MoverGateStats
		{
			std::uint64_t perFrameWalks = 0, ungatedWalks = 0, due = 0, skipped = 0;
			std::uint64_t plans = 0, plansWritten = 0, plansChanged = 0, candidatesSame = 0, perFrameWithoutPlan = 0;
			std::uint64_t mirrorNodes = 0, mirrorGeometries = 0;
		} moverGateStats;
		std::uint32_t moverGateWindow = 0;
		/** @brief Listed in the plan instead of an entry when the root's bound is the entry's only motion. */
		struct MovingRoot
		{
			const void* key = nullptr;  // its reference
			const RE::NiNode* categoryNode = nullptr;
		};
		ankerl::unordered_dense::map<const RE::NiAVObject*, MovingRoot> movingRoots;
		std::size_t movedKeysQueued = 0;
		struct PlacementStats
		{
			std::uint64_t roots = 0, stillRoots = 0;
			std::uint64_t fadeRootsUnmirrored = 0;  // listed without a mirror record
		} placementStats;
		std::array<const RE::NiNode*, Extensions::kViewSets> plannedViewRoots{};  // viewRoots as the planned keys took them. A change makes the set anew
		ankerl::unordered_dense::map<const void*, std::uint32_t> movedFrame;
		// Their roots are listed whatever RootMoves says, since cell updates recompute a still root's bound.
		std::vector<const void*> movedKeys;
		std::uint32_t movedKeysFrame = 0, movedPruneFrame = 0;
		bool moveGating = false;
		std::uint32_t moveUngatedThrough = 0;
		ankerl::unordered_dense::map<const RE::NiAVObject*, bool> rootMotion;
	};
}
