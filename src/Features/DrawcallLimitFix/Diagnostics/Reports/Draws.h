#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>

namespace DCLF::Reports
{
	// The lines are empty when nothing ran.
	std::string FrameValuesLine();
	/** @brief Bytes a frame through the render thread, by where. */
	std::string FrameDataLine();
	void ColourSunTestLine(std::uint32_t a_empty, std::uint32_t a_frames);
	std::string CpuPipelineLine();
}
