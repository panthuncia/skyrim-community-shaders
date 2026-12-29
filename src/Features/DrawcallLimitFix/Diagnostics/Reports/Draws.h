#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <array>
#include <cstdint>
#include <string>

namespace DCLF::Reports
{
	// The lines are empty when nothing ran.
	std::string FrameValuesLine();
	/** @brief Bytes a frame through the render thread, by where. */
	std::string FrameDataLine();
	void PassStatsLine(const std::array<std::array<std::uint64_t, 4>, 4>& a_totals, const std::array<std::uint32_t, 4>& a_samples);
	void ColourSunTestLine(std::uint32_t a_empty, std::uint32_t a_frames);
	std::string CpuPipelineLine();
}
