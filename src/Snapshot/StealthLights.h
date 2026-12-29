#pragma once

#include <cstdint>
#include <string>

/**
 * @brief The stealth light level's lights, on the game thread. AIProcess::CalculateLightValue (SE 38900, AE 39946) sums light lists that the engine's
 * render half maintains, so CS rebuilds them at the call: for the player the world ShadowSceneNode's active lists with the add and remove queues applied,
 * for an NPC the lights whose radius reaches its skin.
 */
namespace Snapshot::StealthLights
{
	void InstallHooks();

	/** @brief The counters since the last call, or empty without the hooks. */
	std::string TakeStatsLine();
}
