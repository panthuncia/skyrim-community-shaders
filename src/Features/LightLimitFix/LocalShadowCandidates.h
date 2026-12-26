#pragma once

#include <cstdint>

namespace LocalShadowCandidates
{
	/** @brief The most lights a selection keeps as shadow candidates, with the sun. The rotation Light Limit Fix publishes leads with as many. */
	inline constexpr std::uint32_t kMax = 8;
}
