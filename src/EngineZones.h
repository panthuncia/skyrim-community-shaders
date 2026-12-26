#pragma once

/**
* @brief The engine-render detector: counts each engine render function the frame still calls, per call site and frame kind, and
* the render functions' calls per frame. Each counted site is a CALL inside an engine function, retargeted to a machine-code stub
* on its own trampoline that counts and jumps on to the call's old target, so it chains onto any hook already written there and
* changes no register the callee reads. CS_SNAPSHOT_DETECT=1 or CS_ENGINE_ZONES=1 installs the sites (AE 1.6.1170; SE 1.5.97 for
* the sites with an SE match). CS_SNAPSHOT_DETECT=1 logs the tables at each load and at exit. CS_ENGINE_ZONES=1 in Tracy builds
* also gives each call a zone while Tracy is connected.
* CS's own calls through a counted site (Util::EngineCallTarget) go past the stub, so the table counts only the engine's calls.
* Release builds (CS_RELEASE_PROFILE) compile the detector out: Install does nothing.
*/
namespace EngineZones
{
	/** @brief Installs the counted call sites when asked for, and registers the detectors' exit report. Call after every other hook is installed. */
	void Install();

	/** @brief Logs the call-site table (under CS_SNAPSHOT_DETECT=1) and writes its summary to the test status. a_when names the moment. */
	void Report(const char* a_when);
}
