#pragma once

#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/Model/Tables.h"

// The pooled table snapshots and their replay, and the publication's sequence, commit and claims.

namespace SceneRenderer::Scene
{
	struct CoordinatorPublication
	{
		std::vector<std::shared_ptr<const void>> retiredImports;  // into the next publication's deltas
		// Written again once no publication holds it.
		std::vector<std::shared_ptr<SceneTables>> tablesPool;
		// A new snapshot is copied whole once, then replayed.
		std::vector<std::uint8_t> tablesPoolReplayable;
		std::vector<std::uint32_t> replaySlots;
		std::vector<std::uint32_t> replaySlotCauses;
		std::vector<std::uint32_t> replayMaterialSlots;
		std::vector<std::uint8_t> replayMaterialMarks, replayGeometryMarks;
		static constexpr std::size_t kReplayMinSlots = 96, kReplayMinMaterials = 24;
		// A material record is about 2.4 KB.
		static constexpr std::size_t kReplayMaterialGrain = 32;
		std::shared_ptr<SceneTables> publishedTables;
		std::shared_ptr<const RetirementNode> publishedRetirement;
		using PublicationDeltas = SceneRenderer::PublicationDeltas;
		std::uint64_t publicationSequence = 0;
		std::uint32_t publicationCommitFrame = 0;  // of the commit the next publication applies
		std::uint32_t publicationCommitToggles = 0;
		ToggleSet publicationCommitToggleSet{};
		std::shared_ptr<const SetSnapshot> publicationClaims;
		std::vector<const RE::BSGeometry*> publicationJoined;
	};
}
