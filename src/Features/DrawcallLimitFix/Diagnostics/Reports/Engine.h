#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>

namespace DCLF::Reports
{
	/** @brief Engine releases on DCLF's threads, any of which is a defect. */
	std::string ReleaseGuardLine();
	/** @brief The stale engine pointers that Engine::Lifetime's accessors refused. */
	std::string LifetimeLine();
}
