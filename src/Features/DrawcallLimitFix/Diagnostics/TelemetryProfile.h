#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <filesystem>
#include <string_view>

// "dclf:telemetry=<label>" runs BasicTelemetry sessions for a test run's phases.
namespace DCLF::Diagnostics
{
	/**
	 * @brief Ends the running phase, writes its files, and starts one named a_label, or none for "off". The default directory is
	 * <log directory>/dclf-telemetry. Present's thread.
	 */
	void TelemetryPhase(std::string_view a_label, const std::filesystem::path& a_directory = {});
	/** @brief At each Present. */
	void TelemetryFrame();
}
