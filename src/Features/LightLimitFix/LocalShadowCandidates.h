#pragma once

#include <cstdint>

namespace LocalShadowCandidates
{
	/**
	 * @brief The most lights a selection keeps as shadow candidates, with the sun. The rotation Light Limit Fix publishes leads with as many.
	 * A frame draws the maps of at most four, one for each channel of the shadow mask (LightSelection::kMaxLights). The selection runs
	 * on the game's camera and the drawn one can see other lights, so it keeps more for the render side to pick from.
	 */
	inline constexpr std::uint32_t kMax = 8;
}
