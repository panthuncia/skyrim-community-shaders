#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>

namespace DCLF::Reports
{
	// The lines are empty when nothing ran.
	std::string FrameValuesLine();
	/** @brief Uploaded bytes a frame through the render thread, by where. */
	std::string FrameDataLine();
	std::string CpuPipelineLine();
}
