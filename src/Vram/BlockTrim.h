#pragma once

#include <cstdint>

/** @brief Frees ORG's allocator's empty blocks over the video memory target (Vram/Target.h), and drains the deferred free queue
*  (Native/FreeSlice.h) when its memory alone pushes use past the limit. */
namespace Vram::BlockTrim
{
	/** @brief After the host's seal. Render owner. */
	void AtFrameEnd();

	/** @brief The next AtFrameEnd checks the budget at once. Any thread. */
	void NotifyFocus(bool a_focused);

	/** @brief For tests: caps the video memory budget (0 removes the cap), also for ORG's allocator, which places windows in system memory
	*  past it. Any thread. */
	void SetTestBudgetLimit(std::uint64_t a_mib);

	/** @brief Logs the allocator's blocks per segment group. Any thread. */
	void LogCensus(const char* a_why);
}
