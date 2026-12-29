#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Diagnostics
{
	/** @brief Registers the observers this run's switches ask for and installs their engine hooks. Once, at PostPostLoad, before DCLF's threads start. */
	void Install();

	/** @brief The report lines and captures Core hands work to (SceneRenderer/Observe/ReportEvents.h). Always, whatever the switches. */
	void InstallReports();
	void InstallEngine();
	void InstallScene();
	void InstallDraws();
}
