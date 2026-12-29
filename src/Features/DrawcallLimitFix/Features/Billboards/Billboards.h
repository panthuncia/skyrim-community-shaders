#pragma once

// Geometry under NiBillboardNodes (dclf-architecture.md, "Billboards and aligned particles"). Core turns its placement rows to the camera each
// render draws with (SceneRenderer/Gpu/PlacementRows/BillboardRow.h). Particle systems there go through DCLF's particle path.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Billboards
{
	Api::Feature Feature();
}
