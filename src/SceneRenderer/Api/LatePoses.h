#pragma once

// A scene graph whose parts a plugin hides after the shadow maps by shrinking nodes, as Improved Camera hides the first-person head and
// arms. The plugin restores the scale by the next frame's start. DCLF looks for a node far smaller than its parent at the game half's end,
// and the next frame's producer applies the shrink to a second copy of the placement and palette rows, which epochs from the depth commit
// on read when the frame's own check confirms the hide. A hide that starts shows one frame late.

#include <string_view>

namespace SceneRenderer::Api
{
	/** @brief root runs on the game thread, at the game half's start and end. Return null unless the plugin may hide parts now. */
	struct LatePoseContribution
	{
		std::string_view name;
		const void* (*root)() = nullptr;
	};
}
