#pragma once

#include "SceneRenderer/Api/CoordinatorComponents.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"

// The attached subtrees' prepares and merges, their fan-out and the attach burst's counters.

namespace SceneRenderer::Scene
{
	struct CoordinatorAttach
	{
		enum class SubtreeSource : std::uint8_t
		{
			AttachEvent,
			CategoryWalk,
		};
		/** @brief The engine has it under another category node. */
		struct ValidationSuspect
		{
			RE::BSGeometry* geometry = nullptr;  // a key, checked again only while tracked
			std::uint64_t captured = 0;          // its mirror record's number
			std::uint64_t number = 0;            // an event number taken after the engine was read
			std::uint64_t round = 0;             // SceneTracker::HeldDetachRounds after the engine was read
		};
		std::vector<ValidationSuspect> validationSuspects;
		std::uint64_t subtreesUnmirrored = 0;       // a category walk's subtrees with a record missing (Miss::Unmirrored)
		std::uint64_t geometriesUnmirrored = 0;     // tracked geometries without a mirror record
		std::uint64_t categoryChildrenMissing = 0;  // new category nodes without a mirror record
		/** @brief Prepares run on any thread, since the mirror and batchPins are frozen while they do. The merge runs in event order. */
		struct HeldKeys
		{
			const void* property = nullptr;
			const void* layer = nullptr;
			const void* fadeNode = nullptr;
			RE::NiRefObject* propertyPin = nullptr;
			RE::NiRefObject* layerPin = nullptr;
			RE::NiRefObject* fadeNodePin = nullptr;
		};
		/** @brief What AddGeometry reads, so the merge only stores. */
		struct GeometryPrep
		{
			RE::BSGeometry* geometry = nullptr;
			Ineligible reason = Ineligible::None;               // what the nodes up to the category node make of it
			const RE::TESObjectREFR* ownerReference = nullptr;  // the actor (Extensions::ActorOwned), or null
			const void* ancestorKey = nullptr;
			const RE::NiNode* source = nullptr;  // its entry class's held parent, such as a face shape's head (EntryRule::holdsParent)
			bool mirrored = false;
			bool ranged = false;
			const void* sunEntry = nullptr;
			RE::NiRefObject* geometryPin = nullptr;
			RE::NiRefObject* sourcePin = nullptr;
			HeldKeys held;
			const RE::TESObjectREFR* sunEntryReference = nullptr;
			Api::Mark mark;
			std::vector<Api::EntryRange> ranges;
		};
		struct SubtreePrep
		{
			RE::NiAVObject* root = nullptr;
			SubtreeSource source = SubtreeSource::AttachEvent;
			RE::NiNode* category = nullptr;
			bool unmirrored = false;  // FindCategoryNode found a record missing
			std::vector<GeometryPrep> geometries;
		};
		// Roots. A root has one to hundreds of geometries.
		static constexpr std::size_t kSubtreeGrain = 4;
		static constexpr std::size_t kSubtreeFanoutMin = 16;
		// Geometries. Lets a few large attaches use the pool below kSubtreeFanoutMin roots.
		static constexpr std::size_t kGeometryGrain = 32;
		static constexpr std::size_t kGeometryFanoutMin = 64;
		std::vector<SubtreePrep> subtreePreps;
		std::vector<std::pair<std::uint32_t, std::uint32_t>> subtreeGeometryIndex;  // PrepareSubtrees' scratch: (prep, geometry)
		struct AttachStats
		{
			std::uint64_t mirrorBatches = 0, mirrorCaptures = 0, mirrorPooled = 0, mirrorRecords = 0;
			double mirrorPrepareMs = 0.0, mirrorApplyMs = 0.0;
			std::uint64_t geometryRounds = 0, geometryPooled = 0, geometries = 0, geometriesPooled = 0;
			std::uint64_t categoriesLeft = 0, categoryMembersDropped = 0, rootsLeftScanned = 0;
			static constexpr std::size_t kMirrorKinds = 5;
			std::array<std::uint64_t, kMirrorKinds> mirrorKindEvents{};
			std::array<double, kMirrorKinds> mirrorKindMs{};
			std::uint64_t replaysSkipped = 0, replaysWalked = 0, updatesKept = 0, updatesForgotten = 0;
			std::uint64_t structuralEvents = 0, detachedGeometries = 0, detachedErased = 0, leafKeys = 0, leafHolds = 0;
			// Records a detach left because a newer capture had taken them (SceneMirror::Below).
			std::uint64_t detachKeptNewer = 0;
			std::uint64_t orphans = 0;
			double ancestorMs = 0.0, detachMs = 0.0, mergeMs = 0.0, leafMs = 0.0;
		} attachStats;
	};
}
