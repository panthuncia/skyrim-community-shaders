#pragma once

// Hooks on the engine's LOD writers. Object LOD: a write that shows or hides a segment sends the shape's drawn ranges to the scene mirror.
// Terrain LOD's noise texture: its material is captured again. See dclf-architecture.md, "Object LOD: segments".

namespace DCLF::Features::Lod
{
	void InstallWriteHooks();
}
