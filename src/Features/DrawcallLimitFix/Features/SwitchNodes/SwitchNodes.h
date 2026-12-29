#pragma once

// DCLF draws the leaves under an NiSwitchNode, such as trees' and harvestables', on frames when every switch on their path selects their
// branch (dclf-architecture.md, "Switch nodes"). Core keeps the selections, since the entry ownership follows every switch below a root.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::SwitchNodes
{
	Api::Feature Feature();
}
