#pragma once

#include <cstdint>
#include <filesystem>

/**
 * @brief What the counters' front end needs from the plugin hosting it.
 */
namespace GpuCounters::Host
{
	/// The render thread's frame counter.
	std::uint64_t FrameCount();
	/// Where the CSV is written.
	std::filesystem::path LogDirectory();
	/// How to build the plugin with Nsight Perf, reported by a build without it.
	const char* BuildHint();
}
