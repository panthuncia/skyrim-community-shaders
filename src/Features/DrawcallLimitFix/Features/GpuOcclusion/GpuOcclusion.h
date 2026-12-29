#pragma once

// Builds the depth pyramid (HZB) that Core's two-phase occlusion test reads (Api/DepthPyramid.h). Without it culling is frustum-only.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::GpuOcclusion
{
	Api::Feature Feature();

	void RegisterPyramid(Api::InstallContext& a_context);
}
