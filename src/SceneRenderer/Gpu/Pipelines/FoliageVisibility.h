#pragma once

#include <cstdint>

namespace SceneRenderer
{
	struct PipelineKey;

	/**
	 * @brief The main view's trees as IDs: the Z-prepass writes each pixel's draw and triangle beside its depth, and compute passes pose the
	 * vertices of what shows and light its pixels (package/Shaders/SceneRenderer/FoliageVisibility.hlsli). On a device without what this
	 * needs, trees are drawn and lit as every other object, and none of the path's stages, pipelines, passes or memory exist.
	 */
	namespace FoliageVisibility
	{
		/** @brief At install, before the engine's targets are declared, whose declaration makes the decision (Supported). */
		void Plan();

		/**
		 * @brief Any thread. Whether this session has the path: the device's features and the switch, decided once, before any stage is
		 * requested. False until then. A failed compile or pipeline never changes it.
		 */
		bool Supported();

		/** @brief Whether the lighting checks its pixels against their triangles (CS_DCLF_FOLIAGE_CHECK). */
		bool Checked();

		/**
		 * @brief Whether a Lighting program of these descriptors has the path's stages: deferred, alpha-tested trees whose alpha is the diffuse
		 * texture's at the mesh's own coordinates.
		 */
		bool ProgramHasStages(std::uint32_t a_pixelDescriptor, std::uint32_t a_runtimeVertex);

		/** @brief Whether a key of such a program is drawn as IDs: opaque draws of the main range. */
		bool KeyDrawsIds(const PipelineKey& a_key);
	}
}
