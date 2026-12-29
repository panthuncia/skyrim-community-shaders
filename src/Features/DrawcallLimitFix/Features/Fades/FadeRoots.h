#pragma once

// The fade-root table, a journaled table family, and the coordinator component that maintains its rows.

#include "SceneRenderer/Api/CoordinatorComponents.h"
#include "SceneRenderer/Api/TableFamilies.h"
#include "SceneRenderer/Scene/Model/Records.h"

#include <ankerl/unordered_dense.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace SceneRenderer::Api
{
	class RootListView;
}

namespace SceneRenderer::Scene
{
	/**
	 * @brief One row per fade node, refcounted by the member slots that draw under it.
	 * A row's object is one of its members and is rechosen when membership changes.
	 */
	struct FadeRootTables
	{
		std::vector<FadeRootStatic> fadeRoots;
		std::vector<std::uint32_t> fadeRootRefs, fadeRootFree;
		std::vector<const void*> fadeRootNode;
		ankerl::unordered_dense::map<const void*, std::uint32_t> fadeRootIndex;
		ankerl::unordered_dense::map<const void*, std::uint32_t> fadeRootSwitch;  // tree LOD switch to root slot
		std::uint32_t fadeRootGenerations = 0;
	};

	// Invalid before InstallFeatures.
	Api::TableFamilyId FadeRootFamilyId();
	Api::CoordinatorComponentId FadeRootComponentId();
	Api::EngineChannelId FadeSnapsChannelId();
	Api::EngineChannelId FadeAmountsChannelId();

	void ViewFadeRoots(const void* a_columns, Api::RootListView& a_out);

	/** @brief Owned roots. */
	std::size_t OwnedFadeRoots();
}
