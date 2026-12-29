#pragma once

#include "Features/CameraLatencyFix/InputTap.h"
#include "Features/CameraLatencyFix/LookHooks.h"

#include <cstdint>
#include <vector>

/**
* @brief The early input poll. The engine polls in the serving thread's "Poll controls" frame job, after Main::UpdatePlayer, so a poll feeds the
* next update. The early poll runs at the start of PlayerCharacter::Update on the main thread instead, and the job skips its own. Paused
* or frozen updates poll inline in Main::Update and start no frame jobs, so they are left alone.
*
* LateLook::Apply runs right after the poll and before the player's update, so none of the game's consumers see the look vector it clears.
*/
namespace CameraLatency::UpdateChain
{
	/** @brief False, with a log line, when another plugin patched the poll job's jump: CS's hook would drop the plugin's. */
	bool SiteIsEngines();

	/** @brief At load, only when SiteIsEngines. */
	void Install();

	/** @brief Any thread. */
	bool Installed();

	/**
	* @brief Main thread, right after the simulation lane's Main::UpdatePlayer. Polls when no frame job does and PlayerCharacter::Update did not
	* run: in the free camera (tfc), which moves by this poll later in the pass, and while the player has no 3D.
	*/
	void PollIfPlayerDidNot(float a_delta);

	/** @brief For the Debug section. Any thread. */
	struct ChainStats
	{
		std::uint64_t earlyPolls = 0;
		std::uint64_t jobSkips = 0;       // Poll controls jobs that skipped their poll after an early one
		std::uint64_t jobPolls = 0;       // Poll controls jobs that polled
		std::uint64_t playerUpdates = 0;
		std::uint64_t lanePolls = 0;  // PollIfPlayerDidNot's
	};
	ChainStats GetStats();

	/** @brief For LookHooks. Any thread, after Install. */
	std::vector<LookHooks::OwnHook> OwnHooks();
}
