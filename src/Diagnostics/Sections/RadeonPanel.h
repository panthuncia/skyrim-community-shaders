#pragma once

// The AMD GPU capture: AMD's Radeon Developer Panel command line tool (CommunityShaders/bin/RadeonDeveloperPanel) as a child process. The
// driver connects to it when the game creates its graphics device, so it starts at plugin load and a changed setting
// (CommunityShaders/AmdGpuCapture.json) applies at the next launch:
// - Profile: an RGP profile, taken in the middle of a diagnostic capture's window.
// - Memory trace: the RMV trace of the whole session, with markers at the window's start and end.
// - Crash dump: an RGD dump and its summaries when the GPU crashes or hangs. The tool outlives the game here to finish the dump; the next
//   launch stops it.
// The tool's files go to <SKSE log folder>/AmdGpuCapture/<date>-<time>/, and the capture adds them to its zip under amd/.

#include <cstdint>

namespace Diagnostics::Sections::Radeon
{
	enum class Mode : std::uint8_t
	{
		Off,
		Profile,        // RGP
		Memory,         // RMV
		Crash,          // RGD
		ProfileTraced,  // RGP with instruction tracing
		Count
	};

	constexpr bool IsProfile(Mode a_mode) { return a_mode == Mode::Profile || a_mode == Mode::ProfileTraced; }

	/**
	 * @brief SKSEPlugin_Load, after the graphics API is chosen and before the device is made: starts the tool when this machine has an AMD
	 * display adapter (or none can be named) and waits for it to listen.
	 */
	void Launch();

	/** @brief Install only. */
	void Register();

	/** @brief Render thread. */
	void DrawControls();
}
