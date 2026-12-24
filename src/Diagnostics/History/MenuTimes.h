#pragma once

// How long a menu took to appear or to go: one log line per change, with the graph builds asked for meanwhile and why.

#include <cstdint>
#include <string_view>

namespace Diagnostics::History::MenuTimes
{
	/** @brief Any thread: now, as the notes below count it (steady_clock, nanoseconds). */
	std::int64_t Now();

	/** @brief The game thread, from the menu's open and close event. a_load: a main or loading menu, which ends what is timed. */
	void NoteMenu(std::string_view a_name, bool a_opening, bool a_load);
	/** @brief The thread that takes over rendering. */
	void NoteRenderingMoved();
	/** @brief The render owner, as it starts to draw a frame of UI that GFx began at a_begun. */
	void NoteUiDrawn(std::int64_t a_begun);
	/** @brief Any thread: a build is asked for. */
	void NoteBuildAsked();

	/** @brief The presenting thread, every Present. Logs what is complete by then. */
	void OnPresent();
}
