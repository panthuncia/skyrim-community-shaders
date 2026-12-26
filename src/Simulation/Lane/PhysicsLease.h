#pragma once

/**
* @brief The Havok plugin lease: with Improved Camera loaded, the main tick waits for a running step, and no step starts while
* HUDMenu::PostDisplay runs its hook, which can swap the player's shape.
*/
namespace Simulation::PhysicsLease
{
	/** @brief At plugin load, from Physics::Install: the lease's tick wait. */
	void Install();

	/** @brief At kDataLoaded, from Physics::OnDataLoaded: the lease's PostDisplay wrap. */
	void OnDataLoaded();
}
