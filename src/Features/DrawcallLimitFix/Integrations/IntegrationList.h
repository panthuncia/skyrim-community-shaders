#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <span>
#include <string>
#include <vector>

namespace DCLF::Integrations
{
	/** @brief Any thread. In install order. */
	std::span<const Api::Feature> List();

	/** @brief Any thread. One "name: status" line per integration. */
	std::vector<std::string> StatusLines();
}
