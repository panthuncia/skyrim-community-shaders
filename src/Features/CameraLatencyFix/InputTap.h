#pragma once

#include "Features/CameraLatencyFix/LookHooks.h"

#include <cstdint>
#include <vector>

/**
* @brief Serves the game's mouse read from the input thread (Input/InputThread.h), in place of the GetDeviceState call in the mouse's poll. The
* game then never acquires the mouse, and never takes the thread's Raw Input registration.
*
* Totals are in mouse counts, and "consumed" is what the game's polls took. Counts that a menu or CS's UI took leave both totals, so no
* render turns by them. The gamepad's look becomes the counts that would give the same turn. Between polls the render side adds the stick's
* time-integral times the gain of the last poll, and the next poll consumes that same turn, so the drawn camera never steps back.
*/
namespace CameraLatency::InputTap
{
	/** @brief Mouse counts, x right and y down, as the device reports them. */
	struct TapCounts
	{
		double x = 0.0, y = 0.0;

		bool operator==(const TapCounts&) const = default;
	};

	/**
	* @brief False, with a log line, when another plugin patched the mouse poll's device read: the tap makes no device call, so the plugin's
	* hook would not run.
	*/
	bool SiteIsEngines();

	/** @brief Starts the input thread and hooks the read. At load, only when SiteIsEngines. */
	void Install();

	/** @brief Any thread. */
	bool Installed();

	/** @brief What the game's polls consumed so far. Any thread. */
	TapCounts Consumed();

	/** @brief Every count so far, unread ones included, plus the gamepad's turn since the game's last poll. Any thread; never blocks. */
	TapCounts Read();

	/** @brief Whether the game's last read gave it any counts. Game poll, after the read. */
	bool LastReadMoved();

	/** @brief The poll's counts did not go to look, so they leave the totals. Game poll, after the dispatch. */
	void DropLastRead();

	/** @brief Counts from no device (a test's) that the poll applied. Game poll. */
	void ConsumeVirtual(TapCounts a_counts);

	/**
	* @brief The game's poll applied the gamepad's look as a_counts (zero without any) over a_seconds. Consumes the turn the render side
	* extrapolated since the last poll and sets the gain it uses until the next. Game poll.
	*/
	void ConsumePad(TapCounts a_counts, double a_seconds);

	struct TapStats
	{
		std::uint64_t gameReads = 0;
		std::uint64_t renderReads = 0;
		std::uint64_t padPolls = 0;     // game polls that set a gamepad gain
	};

	/** @brief Any thread. */
	TapStats GetStats();

	/** @brief For LookHooks; empty before Install. Any thread. */
	std::vector<LookHooks::OwnHook> OwnHooks();
}
