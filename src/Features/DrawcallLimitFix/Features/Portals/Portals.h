#pragma once

// The main camera's portal and occluder walk (PortalViews), the main cull input made from it, and Main::IsRoomVisible answered from it
// (RoomVisibility). The early hooks thunk Main::Update's call of AE 13408, which the entry ownership requires, so without this
// feature DCLF owns no scene entry.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Portals
{
	Api::Feature Feature();

	void RegisterPrograms(Api::InstallContext& a_context);

	// Self-scheduled every 300 published VisibleSets.
	void RoomVisibilityLines();

	/**
	 * @brief With SceneWriterFramework's cell-placement-calls: keeps the last room placements in interiors with rooms for the capture, and with
	 * CS_DCLF_PORTAL_DUMP=2 logs each one (Diagnostics/RoomPlacementTrace.cpp).
	 */
	void InstallRoomPlacementTrace();

	/** @brief Whether the engine's main camera walk runs, so its visibility map is this update's. */
	bool EngineWalkKept();
}
