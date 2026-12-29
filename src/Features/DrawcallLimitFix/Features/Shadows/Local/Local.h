#pragma once

// The Spot, Point and Focus shadow sources, which record the local lights' views and the focus views into boards for the shadow epoch.
// Features/LocalLights owns the light selection.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Shadows::Local
{
	Api::Feature Feature();
}
