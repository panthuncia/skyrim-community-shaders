#pragma once

#include <OpenRenderGraph/MemoryGate.h>

/**
 * @brief The wait for memory the device refused (org::memory::WithMemory, OpenRenderGraph/MemoryGate.h), as CS uses it.
 *
 * Travel fills the memory for moments: the new place's meshes and textures arrive while the GPU still uses the old one's, and staging for
 * them comes on top. A loading or preparation thread that waits goes on once frames finished and freed enough. The render thread never
 * waits. While somebody does, the video memory target (Vram/Target.h) is under the use, so texture streaming and the rest that follows it
 * give memory up.
 */
namespace RenderGraph
{
	/** @brief What a caller does without the memory: CanDoWithout draws something else for now, Must ends the game. */
	using MemoryNeed = org::memory::Need;
	using org::memory::WithMemory;

	/** @brief Tells ORG's gate which threads may wait, who gives memory up, and what is free. Once, with the graph's host. */
	void InstallMemoryGate();
}
