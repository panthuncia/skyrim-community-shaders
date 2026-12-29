#pragma once

// DCLF's blended objects, sorted back to front and drawn at the main pass's blended draw point, and refraction geometry, drawn into the
// refraction normals (dclf-architecture.md, "The forward epoch"). Core owns the forward ranges, the sort, and the shared epoch's submission.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Forward
{
	Api::Feature Feature();

	/** @brief The trigger the blended draw point fires. Install time. */
	void BindTrigger(Api::InstallContext& a_context);

	/** @brief True when it drew the refraction normals, which the caller must then mark for the engine. Render thread, after the colour epoch. */
	bool SubmitForwardEpoch();

	/**
	 * @brief The main pass's blended draw point (SE 99939 +0x54 / +0x551, AE 106584 +0x51 / +0x543), before the water when the camera is under
	 * water. Render owner.
	 */
	void NativeBlendedDraw();

	void RegisterReport(Api::InstallContext& a_context);
}
