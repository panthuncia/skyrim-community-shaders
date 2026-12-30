#pragma once

// The ray scene's census (CS_DCLF_RAY_SCENE_VERIFY=1): what the scene would put in the acceleration structures.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/Extensions/Commits.h"

#include <string>

namespace DCLF::Features::RayScene
{
	/** @brief Install. The census' commit hook. */
	void RegisterCensus(Api::InstallContext& a_context);
	/** @brief Render thread. Asks the next depth commit to log a census of its tables. */
	void AskCensus();
	bool CensusAnswered();
}
