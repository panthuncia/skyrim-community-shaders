#pragma once

#include <cstdint>

/**
* @brief The engine-render detector: counts each engine render function the frame still calls, per call site and frame kind. A counted
* site is a CALL inside an engine function, retargeted to a stub that counts and jumps on to the call's old target, so it chains onto a
* hook already there and changes no register. CS's own calls through a site (Util::EngineCallTarget) go past the stub.
*
* CS_SNAPSHOT_DETECT=1 or CS_ENGINE_ZONES=1 installs the sites (on SE those with an SE match). The first logs the tables at each load
* and at exit; the second gives each call a Tracy zone in Tracy builds. In Release builds (CS_RELEASE_PROFILE) Install does nothing.
*/
namespace EngineZones
{
	/** @brief Renderer::Begin, before the frame's work, on the thread that renders. a_kind is RenderGraph::Frame::Kind. */
	void BeginFrame(std::uint8_t a_kind) noexcept;

	/** @brief Installs the sites when asked for, and registers the exit report. Call after every other hook is installed. */
	void Install();

	/** @brief Logs the call-site table (under CS_SNAPSHOT_DETECT=1) and writes its summary to the test status. a_when names the moment. */
	void Report(const char* a_when);
}
