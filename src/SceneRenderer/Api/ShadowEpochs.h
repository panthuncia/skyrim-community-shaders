#pragma once

#include <cstdint>
#include <string_view>

namespace SceneRenderer::Api
{
	/**
	 * @brief The shadow epoch's work at the engine's shadow points. One contribution only. Render thread, while DCLF runs.
	 *
	 * - beforeViewCoverage: once per render, between adopting the shadow view list and deciding which views are drawn.
	 * - occlusionReady: whether this frame's shadow epoch can draw occlusion map a_map. When not, a_missing names what is missing, and is
	 *   empty when the scene holds nothing to draw into it.
	 * - afterShadowMaps: runs the shadow epoch with the maps taken in a_maps, and returns the maps drawn.
	 */
	struct ShadowEpochsContribution
	{
		void (*beforeViewCoverage)() = nullptr;
		void (*beforeShadowMaps)() = nullptr;
		std::uint32_t (*afterShadowMaps)(std::uint32_t a_maps) = nullptr;
		bool (*occlusionReady)(std::uint32_t a_map, std::string_view& a_missing) = nullptr;
	};
}
