#pragma once

#include <filesystem>
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

// The diagnostic capture's telemetry: one BasicTelemetry session over its frames.
namespace DCLF::Diagnostics
{
	/** @brief Starts the session, whose files go to a_directory. Present's thread. */
	void StartTelemetry(const std::filesystem::path& a_directory);
	/** @brief Ends the session and writes its files. Does nothing without one. Present's thread. */
	void StopTelemetry();
	/** @brief One Present to the next is one telemetry frame. Does nothing without a session. Present's thread. */
	void TelemetryFrame();
}
