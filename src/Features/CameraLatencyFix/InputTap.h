#pragma once

#include <cstdint>

/**
* @brief Camera Latency Fix's input tap (native only): the one reader of the mouse device.
*
* The engine reads the mouse with DirectInput in immediate mode, so each read returns the motion since the previous read. A second
* reader would take counts from the game. The tap owns every real read: the game's poll (BSWin32MouseDevice::Poll's
* GetDeviceState call, SE 67491 +0x5F, AE 68802 +0x74) and the render side's. Each read adds its counts to running totals. The game's
* read gets the counts since the game last read, so the game still sees every count once.
*
* Totals are in mouse counts. "Consumed" is what the game's polls took. Test counts (the "look" command) and the gamepad's look,
* turned into the counts that would give the same turn, are consumed at the poll that applies them.
*/
namespace CameraLatency::InputTap
{
	/** @brief Mouse counts, x right and y down, as the device reports them. */
	struct TapCounts
	{
		double x = 0.0, y = 0.0;

		bool operator==(const TapCounts&) const = default;
	};

	/** @brief Detours the mouse poll's device read. Native only, at load. Fatal if the call site's bytes are not the engine's. */
	void Install();

	/** @brief Whether Install ran. Any thread. */
	bool Installed();

	/** @brief What the game's polls consumed so far. Any thread. */
	TapCounts Consumed();

	/**
	* @brief Render side: reads the mouse now and returns every count read so far, the game's and the render side's. Reads only while
	* the game's own reads succeed (the game has the window and reads it); otherwise it returns the totals without a read.
	*/
	TapCounts Read();

	/** @brief The game's poll applied a_counts that came from no device (test counts, the gamepad's look): they count as read and consumed. */
	void ConsumeVirtual(TapCounts a_counts);

	/** @brief Counters for the Debug section. */
	struct TapStats
	{
		std::uint64_t gameReads = 0;    // the game's reads of the mouse
		std::uint64_t renderReads = 0;  // the render side's reads
		std::uint64_t failedReads = 0;  // reads the device refused (not acquired: the window is in the background)
		std::uint64_t skipped = 0;      // render-side reads skipped because the game's last read failed or is old
	};

	/** @brief The counters so far. Any thread. */
	TapStats GetStats();
}
