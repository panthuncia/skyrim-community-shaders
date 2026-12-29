#pragma once

// Interior Sun's window entry maps on the render graph: one map per sun cascade, as large as the cascade, or half as large for a
// cascade past 2048 texels (R16_UNORM), written in the shadow epoch before the cascades' casters, then read by the colour pass's
// Lighting as frame textures t34, t40 and t41 (Common/WindowShadow.hlsli). The shadow
// commit lists the frame's panes and its sun cascade views; two passes draw the panes into each map with its cascade's own view
// block, then set the cascade's depth from the map, so the casters only add shadow where a window is open. After the casters, a
// third pass closes the detected openings that have none behind them (Openings.h). The maps exist only
// while the cell is an interior with the sun and panes (Vars::InteriorSunWindows); elsewhere they are one texel.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/InteriorSunWindowEntries.h"
#include "SceneRenderer/Api/Feature.h"

#include <array>
#include <cstdint>

namespace DCLF::Integrations::InteriorSun::WindowEntries
{
	// Lighting's NearEntry, FarEntry and DistantEntry (Common/WindowShadow.hlsli, WINDOW_SHADOW_FRAME_TEXTURES).
	inline constexpr std::array<std::uint32_t, kCascades> kEntryRegisters{ 34, 40, 41 };

	/** @brief Render thread. Whether this frame's shadow commit drew the entry maps, which the colour pass and the sun's mask then read. */
	bool DrewThisFrame();

	/** @brief The passes, which the schedule names in every install. None is made while the window shadows are off (PassDef::present). */
	void RegisterPasses(Api::InstallContext& a_context);
	/** @brief The commit hook and the frame textures, while the window shadows are on. */
	void Install(Api::InstallContext& a_context);
}
