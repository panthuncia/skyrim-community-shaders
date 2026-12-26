#pragma once

/**
 * @brief The test commands of features and engine ports, each working through its owner's public functions. A command exists when
 * its owner is there, so a step that calls one of a feature that is off fails. Not in Release builds (CS_RELEASE_PROFILE).
 */
namespace Testing::Providers
{
#if defined(CS_RELEASE_PROFILE)
	inline void Register() {}
	inline void RegisterDevBenchTool() {}
#else
	/** @brief Main thread, kPostPostLoad, after the features': registers every command below whose owner is there. */
	void Register();

	/** @brief Main thread, kDataLoaded, when the DevBench host's interface is ready: the tool that queues test commands in a running game. */
	void RegisterDevBenchTool();

	void RegisterCameraLatencyFix();
	void RegisterExtendedMaterials();
	void RegisterImageSpace();
	void RegisterPhysicalSky();
	void RegisterPhysics();
	void RegisterRayScene();
	void RegisterRenderDoc();
#endif
}
