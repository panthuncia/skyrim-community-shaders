#pragma once

#include <cstdint>

/** @brief Chosen from a grass type's GRAS record when the engine loads it. */
enum class GrassWindClass : uint32_t
{
	kNormal = 0,      // Full grass wind.
	kStill = 1,       // Low ground cover its author froze with a near-zero wave period: no wind at all.
	kUnderwater = 2,  // Placed under water: the vanilla wave along the model's own axis, no air wind.
};

namespace GrassShared
{
	struct GrassWind
	{
		GrassWindClass windClass = GrassWindClass::kNormal;
		bool pinBase = true;  // GrassMeshLibrary::NeedsBasePin of the full mesh
	};
}
