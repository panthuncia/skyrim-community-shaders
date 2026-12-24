#pragma once

/**
* @brief The one entry from CS's startup into the engine-on-graph subsystems. Hooks.cpp and State.cpp call these, so a new
* subsystem is added here and nowhere else.
* Device-time hooks stay where the device is made, and per-call seams stay at their call sites.
*/
namespace RenderGraph::Engine
{
	/** @brief Whether the frame runs on the render graph. It always does. */
	constexpr bool GraphMode() { return true; }

	/**
	* @brief Whether CS drives the world's frame: Main::DrawFrame's world branch runs CS's driver (Native/RenderScene.h), so the engine's
	* Main::RenderScene with its culls, registrations and passes is not entered, and a render half reads the frame from what the game half
	* captured. It always does.
	*/
	constexpr bool DrivesFrame() { return true; }

	/** @brief Main thread, from Hooks::Install. The install order matters for nested detours. */
	void InstallGameHooks();

	/** @brief State::Setup, after RenderGraphRuntime::Initialize and before the features' SetupResources. */
	void Setup();

	/**
	* @brief State::Setup, after the features' SetupResources, so HDR's UI texture exists. Builds every pending graph so the
	* primary-path clients are in place before the first frame. Render thread, between frames.
	*/
	void PostSetup();
}
