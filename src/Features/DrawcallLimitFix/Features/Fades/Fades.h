#pragma once

// Steps the fades of the nodes that drawn geometry sits under, as their OnVisible does, and writes the results back onto the nodes.
// See dclf-architecture.md, "Fades on the GPU". Must stay last in FeatureList.cpp, so shared registrations keep their order.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Fades
{
	Api::Feature Feature();
	/** @brief Any thread, lock-free, after a store to a 3D root's fadeAmount or LOD type. The next pass takes it, without a wake. */
	void PushFadeAmount(RE::NiAVObject* a_root);
}
