#pragma once

// Turns every engine store to NiAVObject's kHidden bit into an event, via SceneWriterFramework patches. See dclf-architecture.md,
// "Hidden bits by event".

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::HiddenNodes
{
	Api::Feature Feature();

	/** @brief Detours the hair visibility function (SE 24220, AE 24724) after every plugin's kDataLoaded hooks. Main thread, at kDataLoaded. */
	void InstallHairVisibility();
}
