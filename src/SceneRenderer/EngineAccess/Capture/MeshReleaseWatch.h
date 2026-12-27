#pragma once

// Watches meshes swapped outside the engine's writers.
//
// XPMF stores a new TriShape straight into a geometry in the world (rendererData) and then releases the old one through the engine's
// buffer manager. No engine writer runs and it reports nothing. The release is the event:
// - a detour names each TriShape that a plugin's own code releases, in the order of the scene's other writes;
// - the scene lane finds the geometries whose records still name that mesh (MeshHolders) and hands them over (NoteHolder);
// - the main thread compares each one's live mesh with the record's at its next frame start, and captures it again when they differ.
// Many releases belong to no swap, or to one that was reported already. Then the meshes are equal and nothing is captured.

namespace RE
{
	class BSGeometry;
}

namespace SceneRenderer::MeshReleaseWatch
{
	/** @brief Main thread, PostPostLoad. */
	void Install();

	/** @brief The scene lane: a_geometry's record names a_mesh, which a plugin released. Held until the main thread's next CheckHolders. */
	void NoteHolder(RE::NiPointer<RE::BSGeometry> a_geometry, const void* a_mesh);

	/** @brief Main thread, at the frame values' input point. On any other thread it does nothing and the holders wait. */
	void CheckHolders();
}
