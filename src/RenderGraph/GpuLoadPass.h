#pragma once

/**
 * @brief CS_GPU_LOAD's fixed GPU load, a graph compute pass at the Present anchor, so that a frame made cheaper by a test does not run into
 * the frame's floor. Compiled out of Release builds. Render thread only. Header free of ORG and Vulkan includes.
 */
namespace GpuLoadPass
{
	/** @brief At Present, before the Present anchor: this frame's anchor runs the load. The first call registers the pass. */
#if defined(CS_RELEASE_PROFILE)
	inline void OnPresent() {}
#else
	void OnPresent();
#endif
}
