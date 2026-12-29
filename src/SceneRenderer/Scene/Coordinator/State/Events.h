#pragma once

#include "SceneRenderer/Api/EntryRanges.h"

// Changed properties and nodes, the switches' selections, and the entries' drawn ranges.

namespace SceneRenderer::Scene
{
	struct CoordinatorEvents
	{
		// Set from the attach's capture, then by the entry's component, such as object LOD's.
		ankerl::unordered_dense::map<const RE::BSGeometry*, std::vector<Api::EntryRange>> entryRanges;
		std::vector<const void*> propertyChanged;
		std::vector<RE::NiPointer<RE::NiAVObject>> nodeChanged;
		ankerl::unordered_dense::set<const void*> switchesSelected;  // SceneMirror::TakeSwitchesSelected, for the next walk. Keys only
		// With switchResync EntryOwnership must read them all.
		std::vector<const RE::NiAVObject*> switchesApplied;
		bool switchResync = true;
	};
}
