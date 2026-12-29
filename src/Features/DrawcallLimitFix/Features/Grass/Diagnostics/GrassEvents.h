#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>

namespace DCLF::Features::Grass
{
	/** @brief On a frame DCLF owns grass, which leaves a hole. For the report. */
	struct GrassMissed
	{
		std::uint32_t frame;
		std::uint64_t instanceSlots, bufferInstances, bucketSlots, bufferBuckets, shapeSlots, bufferShapes, meshSlots, bufferMeshes;
	};
}
