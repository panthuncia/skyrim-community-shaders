#pragma once

#include <cstdint>
#include <string>

/**
 * @brief The test command "foreigncompute": a plugin's compute work read back on the CPU, as a GPU physics plugin does it, made
 * from code outside CS and the game so ForeignDraws routes it to the side device.
 *
 * Each game update it polls its staging buffers without waiting, then dispatches a shader that adds one to a counter and copies the
 * counter to the next staging buffer. Each dispatch must run once and before its copy, so the counter read back advances by one per
 * update, a few updates late.
 * Not in Release builds (CS_RELEASE_PROFILE).
 */
namespace Testing::ForeignCompute
{
	/** @brief Main thread: dispatches in each of the next a_updates game updates. */
	void Start(std::uint32_t a_updates);

	/** @brief Main thread, each game update (Testing::OnGameUpdate): the poll, the dispatch and the copy, while it runs. */
	void OnGameUpdate();

	/**
	 * @brief Logs the dispatches, the results read and how far the counter moved between results. False with a_error when the
	 * counter fell behind the dispatches or a result skipped values.
	 */
	bool Check(std::string& a_error);
}
