#pragma once

#include <ORGModuleServices/Host/PresentTimings.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
 * @brief GPU timings from the render graph's timestamp queries, for the event timers (CS_GPU_EVENT_TIMERS). Kept recordings are timed per
 * list, or per pass with CS_ORG_RECORDING_TIMESTAMPS=1. This header stays free of Vulkan includes.
 */
namespace GpuTimingSource
{
	// Range::submitQpc is QueryPerformanceCounter's.
	using org::services::host::Frame;
	using org::services::host::Queue;
	using org::services::host::Range;
	using org::services::host::RangeKind;

	/** @brief Never in Release builds. */
	bool Collecting();

	/** @brief After the runtime submitted the epoch. Render thread. */
	void OnEpochSubmitted(std::uint64_t a_hostFrame, const char* a_stage);

	/** @brief The host's completed-frame callback, on the host thread with async epochs. */
	void OnCompletedFrame(std::uint64_t a_hostFrame, const org::runtime::IStatisticsService& a_stats);

	/** @brief A range timed outside the graph's queries, such as the native present copy. It joins the newest Present still waiting for its
	*  epochs, or the next one. RangeKind::Sub keeps it out of the queue walk. Any thread. */
	void AddExternalRange(Range a_range);

	/** @brief Hands on every earlier Present whose epochs have all completed, oldest first. Render thread. */
	void OnPresent();

	/** @brief Frames from the next one on form a window, logged as one block once its last frame has completed; "-" is not logged. Windows
	*  replace the interval's log (the org:gpu-window test command). Render thread. */
	void StartWindow(std::string_view a_label);
}
