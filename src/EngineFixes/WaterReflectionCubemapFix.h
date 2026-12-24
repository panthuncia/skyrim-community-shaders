#pragma once

/**
 * @brief Keeps the engine's reflection cube current outdoors, where Dynamic Cubemaps and IBL read it every frame, and clears it
 * when the scene changes. The capture's water update (RenderGraph/Native/WaterEffects.cpp) calls it.
 */
struct WaterReflectionCubemapFix
{
	/** @brief Whether the cell or worldspace changed since the last call. Game side. */
	static bool SceneChanged();

	/** @brief Clears the reflection cube's faces. Render side. */
	static void ClearCubemap();

	/** @brief Updates CS's exterior reflection on a sky-lit exterior frame. Call it only when no water reflection rendered a face that frame. */
	static void RenderExteriorCubemap(bool a_mapOpen);

private:
	/** @brief CS's own dynamic reflection, built like an exterior water's; it lives for the session. */
	static inline RE::TESWaterReflections* exteriorReflections = nullptr;
};
