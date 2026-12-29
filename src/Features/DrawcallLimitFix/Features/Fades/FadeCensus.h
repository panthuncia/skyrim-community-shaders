#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <string>
#include <vector>

namespace DCLF::Fades
{
	/** @brief Render thread. One "<name> <value>" line per growable container outside the scene lane, for the diagnostic capture. */
	std::vector<std::string> RenderGrowthLines();
}
