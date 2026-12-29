#pragma once

// How the process's memory went over the whole session: a row every few seconds and one at each load, in a fixed number of rows. When
// they are full, every second plain row goes and the time between rows doubles, so a long session is as small as a short one. A capture
// takes it as history/memory.csv. Each load and every tenth minute also write a log line, which a crash's zip has too.

#include <cstdint>
#include <string>
#include <string_view>

namespace Diagnostics::History::Memory
{
	/** @brief The game thread: the loading menu or the main menu came or went. The next row is named by it. */
	void NoteMenu(std::string_view a_menu, bool a_opening);

	/** @brief The hang watchdog's thread, once a second. */
	void Tick();

	/** @brief The rows so far. Any thread. a_now: the capture's place on Util::ClockNs, which its rows count from. */
	std::string Csv(std::int64_t a_now);
}
