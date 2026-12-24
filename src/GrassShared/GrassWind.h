#pragma once

#include <cstdint>

/** @brief How a grass type takes the grass wind, chosen from its GRAS record when the engine loads the type. */
enum class GrassWindClass : uint32_t
{
	kNormal = 0,      // Full grass wind.
	kStill = 1,       // Low ground cover its author froze with a near-zero wave period: no wind at all.
	kUnderwater = 2,  // Placed under water: the vanilla wave along the model's own axis, no air wind.
};

namespace GrassShared
{
	/** @brief How a grass shape takes the wind. */
	struct GrassWind
	{
		GrassWindClass windClass = GrassWindClass::kNormal;
		bool pinBase = true;  // GrassMeshLibrary::NeedsBasePin of the full mesh
	};
}
