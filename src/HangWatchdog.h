#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

// The render thread's watchdog, on a thread of its own. When no Present came for CS_HANG_WATCHDOG seconds (15 by default, 0 turns it
// off), it has the crash dump helper (CrashDump.h) write CommunityShaders-Hang-<time>.txt and .dmp beside the log: every thread's stack
// and a minidump. One report a stall, at most three a session. In a test run a hang ends the run with the outcome hang (src/Testing).
//
// Shader compiles and attaching cells count as beats, so a cold shader cache or a long load is no hang. It waits while the engine is
// deactivated (a lost focus without bAlwaysActive), a debugger is attached or a file dialog is open (PlayerWaitScope).
//
// It also logs the main thread's stack once when the game has not updated for five seconds outside a load, and how long that lasted.

namespace HangWatchdog
{
	/** @brief kDataLoaded. */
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

	/** @brief Render thread. */
	void OnPresent();

	/** @brief Main thread. */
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
	 * @brief Any thread: from now on the main thread's stack is sampled every few milliseconds of a long update. It is stopped only while
	 * its stack is copied. Returns the session's number, 0 when the watchdog does not run.
	 */
	std::uint32_t BeginSlowSamples();
	void EndSlowSamples() noexcept;
	/** @brief Any thread: the newest samples, complete up to the last one taken. Their session can be an older one. May be null. */
	std::shared_ptr<const SlowSamples> TakenSlowSamples();

	/** @brief Any thread: writes a hang report now, for a stall found elsewhere, with a_thread's stack first (0 for none). Waits for it. */
	void WriteReport(std::string_view a_why, std::uint32_t a_thread);
}
