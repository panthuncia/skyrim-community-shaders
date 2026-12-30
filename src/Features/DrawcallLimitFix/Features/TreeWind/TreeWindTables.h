#pragma once

#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWind.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/TableFamilies.h"

#include <ankerl/unordered_dense.h>

#include <cstdint>
#include <vector>

namespace SceneRenderer
{
	struct SceneTables;
}

namespace DCLF::Features::TreeWind
{
	/** @brief A slot per tree node, refcounted by members. Each slot's generation is its row tag. */
	struct TreeTables
	{
		std::vector<TreeStatic> trees;
		std::vector<std::uint32_t> treeRefs, treeFree;
		std::vector<const void*> treeNode;
		ankerl::unordered_dense::map<const void*, std::uint32_t> treeIndex;
		std::uint64_t treesContentEpoch = 0;
		std::uint32_t treeGenerations = 0;
	};

	Api::TableFamilyId TreeFamilyId();
	/** @brief Empty ones before the coordinator first wrote them. */
	const TreeTables& TreesOf(const SceneTables& a_tables);
}
