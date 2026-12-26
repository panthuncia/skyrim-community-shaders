#pragma once

// Calls a feature's engine hooks make when the engine writes a material or a property's shading in place, so Core's records follow.

namespace RE
{
	class BSShaderMaterial;
	class BSShaderProperty;
}

namespace SceneRenderer::Api
{
	/** @brief Any thread, lock-free, after the engine's write. Recaptures the material. Null is ignored. */
	void NoteMaterialWritten(const RE::BSShaderMaterial* a_material);
	/** @brief Any thread, lock-free, after the engine's write. The next shading sample resamples the property. Never null. */
	void NotePropertyShading(const RE::BSShaderProperty* a_property);

	/**
	 * @brief Main thread, around a plugin's own update that gives effect properties a material and then goes on storing into it, on later
	 * runs with no engine call. Every effect property given a material in between is followed: it is compared after this run and each
	 * later one, and taken again when it moved, until nothing else holds it. For a call of the plugin's that Compat hooks.
	 */
	void BeginRepeatedWriter();
	void EndRepeatedWriter();
}
