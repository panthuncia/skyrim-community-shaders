#pragma once

// Interior Sun's window entry maps, as the features read them: one map per sun cascade, in which Lighting and the volumetric light
// find the open windows. Drawcall Limit Fix's integration draws them
// (Features/DrawcallLimitFix/Integrations/InteriorSun/WindowEntries.h).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace DCLF::Integrations::InteriorSun::WindowEntries
{
	inline constexpr std::uint32_t kCascades = 3;
	inline constexpr std::array<std::string_view, kCascades> kEntryIds{ "InteriorSun::WindowEntriesNear", "InteriorSun::WindowEntriesFar",
		"InteriorSun::WindowEntriesDistant" };

	/** @brief Render thread, at CS's setup with the render graph. Declares and publishes the maps and queues the programs. */
	void Setup();

	/** @brief Render thread. Whether the entry maps are declared, so their ids are published. */
	bool Declared();
}
