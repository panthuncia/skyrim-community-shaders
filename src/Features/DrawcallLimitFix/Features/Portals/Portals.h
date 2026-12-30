#pragma once

// The main camera's portal and occluder walk (PortalViews), the main cull input made from it, and Main::IsRoomVisible answered from it
// (RoomVisibility). The early hooks thunk Main::Update's call of AE 13408, which InstallUpdateEntry requires, so without this
// feature DCLF does not start.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Portals
{
	Api::Feature Feature();

	void RegisterPrograms(Api::InstallContext& a_context);

	/** @brief Whether the engine's main camera walk runs, so its visibility map is this update's. */
	bool EngineWalkKept();
}
