#pragma once

#include <string_view>

/**
 * @brief The plugin lease: with Improved Camera loaded, no Havok step runs beside its hook in HUDMenu::PostDisplay, which can swap the player's
 * shape. With CS_HAVOK_TIMING=1 also the ragdoll loop's timings, in the log with Physics' segments.
 */
namespace Simulation::PhysicsCost
{
	/** @brief At plugin load. */
	void Install();

	/** @brief At kDataLoaded: wraps PostDisplay. */
	void OnDataLoaded();

	/** @brief Main thread: logs this segment's counters. */
	void Report(std::string_view a_segment);

	/** @brief Main thread, at a test mark. */
	void Reset();
}
