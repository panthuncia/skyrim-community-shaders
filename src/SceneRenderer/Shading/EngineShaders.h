#pragma once

#include "SceneRenderer/EngineAccess/EngineAccess.h"

namespace SceneRenderer
{
	/**
	 * @brief The engine's BSLightingShader instance (0x14338ca00) DCLF's programs come from, as the game half captured it. Null before the engine
	 * makes it.
	 * Set on the game thread before the frame's inputs are posted, so the scene lane only reads what was set before it.
	 */
	class EngineShaders
	{
	public:
		static RE::BSShader* Lighting() { return lighting; }
		static void SetLighting(RE::BSShader* a_shader) { lighting = a_shader; }

	private:
		static inline RE::BSShader* lighting = nullptr;
	};
}
