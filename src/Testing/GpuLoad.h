#pragma once

/**
 * @brief A steady GPU load for pacing tests: a compute pass whose GPU time is held at CS_GPU_LOAD_MS, or at what the test command
 * gpuload.ms=<ms> asks for. It is made only with the switch set, and never lasts longer than kMostMs (GpuLoad.cpp) a frame.
 */
namespace Testing::GpuLoad
{
	/** @brief Render thread, at CS's setup, after the features' and before the setup's graph build. */
	void Setup();
}
