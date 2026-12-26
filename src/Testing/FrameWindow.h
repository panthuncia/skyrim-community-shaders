#pragma once

#include <string>

/** @brief The test command "frame-window": the frame times of labelled stretches of a run. Not in Release builds (CS_RELEASE_PROFILE). */
namespace Testing::FrameWindow
{
	/** @brief Render thread. Logs the frame times since the last call, under its label, and starts a stretch of a_label. "-" logs nothing. */
	void Start(const std::string& a_label);

	/** @brief Every Present. */
	void OnPresent();
}
