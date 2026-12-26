#pragma once

// Foliage: the main view's trees lit from the IDs the Z-prepass writes (SceneRenderer/Gpu/Pipelines/FoliageVisibility.h). The passes sort
// the screen's foliage pixels into lists of one bucket, pipeline row and material row each, pose the vertices of the draws that show once,
// and light the lists in compute. A session without the path has none of them.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Foliage
{
	/** @brief The lighting's samplers with the frame's mip bias (Common/DCLFObjects.hlsli, FoliageSamplers). */
	inline constexpr std::uint32_t kSamplersRegister = 44;

	Api::Feature Feature();

	void RegisterPasses(Api::InstallContext& a_context);
}
