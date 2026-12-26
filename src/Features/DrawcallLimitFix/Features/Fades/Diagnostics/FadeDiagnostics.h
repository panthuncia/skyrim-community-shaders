#pragma once

// Fades' diagnostics: the report lines.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Fades
{
	void RegisterReport(Api::InstallContext& a_context);
}
