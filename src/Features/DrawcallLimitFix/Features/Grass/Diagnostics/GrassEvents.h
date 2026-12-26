#pragma once

// The depth commit's hole event, for the report.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>

namespace DCLF::Features::Grass
{
	/** @brief The depth commit could not draw grass on a frame DCLF owns it, leaving a hole. */
	struct GrassMissed
	{
		std::uint32_t frame;
		std::uint64_t instanceSlots, bufferInstances, bucketSlots, bufferBuckets, shapeSlots, bufferShapes, meshSlots, bufferMeshes;
	};
}
