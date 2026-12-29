#pragma once

// Core never includes Schedule/. The shell hands the schedule to Extensions::InstallFeatures.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Epochs.h"

namespace DCLF::Schedule
{
	/** @brief Every epoch, its shape, and its passes' keys in order. */
	const Api::FrameSchedule& Frame();
}
