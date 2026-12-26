#pragma once

/**
* @brief The Havok plugin lease: with Improved Camera loaded, the main tick and HUDMenu::PostDisplay wait while a step runs, so its
* collision bumper never swaps the player's shape beside a step.
*/
namespace Simulation::PhysicsLease
{
	/** @brief At plugin load, from Physics::Install: the lease's tick wait. */
	void Install();

	/** @brief At kDataLoaded, from Physics::OnDataLoaded: the lease's PostDisplay wrap. */
	void OnDataLoaded();
}
