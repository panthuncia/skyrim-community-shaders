#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>

namespace DCLF::Reports
{
	/** @brief With the features' lines at the same point. Render thread, Present. */
	void EntryOwnershipLines(std::uint32_t a_frame);

	/** @brief Engine releases on DCLF's threads, any of which is a defect. */
	std::string ReleaseGuardLine();
	/** @brief The stale engine pointers that Engine::Lifetime's accessors refused. */
	std::string LifetimeLine();
}
