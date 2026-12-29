#pragma once

#include "SceneRenderer/Scene/Coordinator/EntrySpaceTable.h"
#include "SceneRenderer/Scene/EntrySpace.h"

// The entries whose every geometry DCLF draws, and their index space.

namespace SceneRenderer::Scene
{
	struct CoordinatorCandidates
	{
		ankerl::unordered_dense::set<const RE::NiAVObject*> entryCandidateSet;
		// A changed signature moves the generation.
		ankerl::unordered_dense::map<const RE::NiAVObject*, std::uint64_t> ownSignature;
		std::vector<const RE::NiAVObject*> entriesDirty;
		ankerl::unordered_dense::set<const RE::NiAVObject*> entriesForced;  // an attach or detach changed their subtree
		std::shared_ptr<const EntrySpace> entryCandidates;
		std::uint32_t entryCandidatesGeneration = 0;
		EntrySpaceTable entryTable;
		std::uint32_t candidateVersions = 0;
	};
}
