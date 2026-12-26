#pragma once

#include <cstdint>
#include <filesystem>

/**
 * @brief What the counters' front end needs from the plugin hosting it, so it is host-independent.
 *
 * The host implements these in its own translation unit (GpuCountersHost.cpp here).
 */
namespace GpuCounters::Host
{
	/// The render thread's frame counter.
	std::uint64_t FrameCount();
	/// The directory of the plugin's log; the CSV is written there.
	std::filesystem::path LogDirectory();
	/// How to build the plugin with Nsight Perf, reported by a build without it.
	const char* BuildHint();
}
