#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <filesystem>
#include <functional>
#include <string_view>

// "dclf:telemetry=<label>" runs BasicTelemetry sessions for a test run's phases.
namespace DCLF::Diagnostics
{
	/**
	 * @brief Ends the running phase, writes its files, and starts one named a_label, or none for "off". The default directory is
	 * <log directory>/dclf-telemetry. Present's thread.
	 * @return False when the ended phase's files could not be written, which is logged.
	 */
	bool TelemetryPhase(std::string_view a_label, const std::filesystem::path& a_directory = {});

	/**
	 * @brief Ends the running phase without writing its files: the function returned does that, on any thread. It gives false when they
	 * could not be written, which is logged. Present's thread.
	 */
	std::function<bool()> EndTelemetry();
}
