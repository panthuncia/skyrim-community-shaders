#pragma once

// Which skinned shapes are DCLF's. Core keeps the path a skinned shape takes once its class is on.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Skins
{
	Api::Feature Feature();
	void RegisterReport(Api::InstallContext& a_context);
}
