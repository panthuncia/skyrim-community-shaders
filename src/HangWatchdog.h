#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

// The render thread's watchdog. Every Present beats it. A thread of its own checks once a second, and when the render thread has not
// presented for CS_HANG_WATCHDOG seconds (15 by default, 0 turns it off) it asks the crash dump helper (CrashDump.h) for every
// thread's stack, the render thread's first, as text, plus a minidump. Both go beside the log as CommunityShaders-Hang-<time>.txt
// and .dmp.
//
// Shader compiles and loading progress (cells attaching) count as beats, so a cold shader cache does not trip it. A loading screen
// that neither presents nor makes progress still does. In a test run a hang ends the run with the outcome hang (src/Testing).
//
// A game that stops rendering because it lost focus is not a hang: while the engine is deactivated (a tab-out without bAlwaysActive)
// the watchdog waits, and a stall counts from when it is active again. It also waits while a debugger is attached or a file dialog
// is open (PlayerWaitScope). One report is
// written per stall, at most three a session; a stall that ends is logged with its length.
//
// The render thread presents on while the main thread stands still, so the same thread also watches the game's updates. When none has
// come for five seconds outside a load, it logs the main thread's stack once, and how long the stop lasted when it ends.

namespace HangWatchdog
{
	/** @brief kDataLoaded: starts the watchdog thread. It watches from the next Present on. */
	void Start();

	/** @brief Any thread: milliseconds since Windows started, without the time it slept, so a sleep of the PC is not a stall. */
	std::uint64_t AwakeMs();

	/** @brief Any thread: no more reports, for an error box that holds the render thread until the player closes the game. */
	void Ignore();

	/** @brief Any thread: while one lives, the thread waits for the player in a dialog, and a missing Present or update is no hang. */
	class PlayerWaitScope
	{
	public:
		PlayerWaitScope() noexcept;
		~PlayerWaitScope();
		PlayerWaitScope(const PlayerWaitScope&) = delete;
		PlayerWaitScope& operator=(const PlayerWaitScope&) = delete;
	};

	/** @brief Render thread, every Present: the beat. */
	void OnPresent();

	/** @brief Main thread, every Main::Update: the game's beat. */
	void OnMainUpdate();

	/** @brief The main thread's stack at one moment of a long update. */
	struct SlowSample
	{
		std::int64_t at = 0;            // QueryPerformanceCounter
		std::uint64_t sinceBeatMs = 0;  // since the last Main::DrawFrame
		std::size_t count = 0;
		std::array<std::uintptr_t, 48> frames{};  // count of them, innermost first
	};
	struct SlowSamples
	{
		std::uint32_t session = 0;  // the number BeginSlowSamples gave
		std::vector<SlowSample> rows;
	};
	/** @brief An update is long when Main::DrawFrame has not come for this long: twice the 60 Hz step. */
	inline constexpr std::uint64_t kSlowUpdateMs = 35;

	/**
	 * @brief Any thread, while a capture records: from now on the watchdog's thread samples the main thread's stack every few
	 * milliseconds of a long update. It stops the main thread only while it copies the stack. Returns the session's number, 0 when the
	 * watchdog does not run.
	 */
	std::uint32_t BeginSlowSamples();
	void EndSlowSamples() noexcept;
	/** @brief Any thread: the newest samples, complete up to the last one taken. Their session can be an older one. May be null. */
	std::shared_ptr<const SlowSamples> TakenSlowSamples();

	/**
	 * @brief Any thread: writes a hang report now, for a stall found elsewhere (a lane that stopped while frames go on). Logs a_why and
	 * the render graph's state, then asks the helper for every thread's stack, a_thread's first (0 for none), and a minidump. Returns
	 * once they are written or the helper gave up.
	 */
	void WriteReport(std::string_view a_why, std::uint32_t a_thread);
}
