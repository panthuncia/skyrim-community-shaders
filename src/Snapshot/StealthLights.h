#pragma once

#include <cstdint>
#include <string>

/**
* @brief The stealth light level's light membership, from game data on the game thread.
*
* AIProcess::CalculateLightValue (SE 38900, AE 39946) sums lights the render half maintains: the world ShadowSceneNode's active lists for
* the player, and the skin property's light list for an NPC. CS rebuilds both at the call: the active lists with the add and remove
* queues applied, and for an NPC the lights whose radius reaches its skin. The engine's lists are left alone.
*/
namespace Snapshot::StealthLights
{
	/** @brief Called by SideEffects::InstallHooks. */
	void InstallHooks();

	/** @brief The counters since the last call, or empty without the hooks. */
	std::string TakeStatsLine();
}
