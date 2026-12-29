#pragma once

#include <optional>

/**
 * @brief The one owner of the process's effect on the mouse cursor and on which window has the focus.
 *
 * Windows lets any process confine, move or hide the cursor whatever window has the focus, and the engine, SKSE plugins (SSE Display Tweaks),
 * overlays and CS all do. So the calls are detoured in user32 itself, and act only while the game's window has the focus:
 *  - ClipCursor and SetCursorPos are dropped otherwise. Whoever confines the cursor does so again when the window is activated.
 *  - ShowCursor's count is kept for the callers, but never hides the cursor over an unfocused window.
 *  - SetCapture is dropped while another process has the focus, and losing the focus releases what was confined or captured.
 *
 * Once the window has had the focus, the game's own calls cannot take it back from another process, only its user can. With
 * CS_WINDOW_BACKGROUND=1 that is so from the start: the window opens behind the others.
 *
 * The engine's keyboard and mouse are opened to read only while the window has the focus, also when it opened without it.
 */
namespace Input::CursorGate
{
	/** @brief Before the game makes its window. */
	void Install();

	/** @brief Before all other handlers of the window. Gives the answer when the message was handled here. Window thread. */
	std::optional<LRESULT> HandleMessage(HWND a_window, UINT a_message, WPARAM a_wParam, LPARAM a_lParam);

	/** @brief Any thread. */
	void ReleaseIfUnfocused();

	/** @brief Whether the callers' display count hides the cursor over the game's window. Any thread. */
	bool Hidden();

	/** @brief Whether Windows is moving or sizing the window, or shows its system menu, when the user needs the cursor outside. Any thread. */
	bool InWindowLoop();

	/** @brief Takes the focus on purpose (a click, or a test's step). False when Windows refuses. Any thread. */
	bool TakeForeground();
}
