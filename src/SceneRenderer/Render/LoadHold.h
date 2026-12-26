#pragma once

// The hold after every load. The loading screen stays up until DCLF draws the load's objects, so nothing pops in.
// The load coordinator (SE 13214 / AE 13363) ends a load by posting the loading menu's close at +0x211. The hold keeps that
// message, so the menu stays open, keeps presenting and pauses the game while the world's frames run under it.
// A load with no loading menu, or a re-entry when the map menu opens or closes, holds the presents instead.
// A menu that freezes the background does so only once the hold ended (FreezeTest).
// It ends after two settled frames in a row, or after a stall. The main thread standing still behind the kept menu is not one.
//
// Install, the hooks and OnFrameStart run on the game side, which starts holds. The frame end on the render side judges and ends them.
// Neither waits for the other: a hold starts as one published value, and its state is one word.

#include <cstdint>
#include <string>
#include <string_view>

namespace SceneRenderer::LoadHold
{
	/** @brief Main thread, PostPostLoad. Installs the load coordinator hooks. They chain through another plugin's hook; any other change at a site is fatal. */
	void Install();

	/** @brief Any thread. Whether a hold is in effect. */
	bool Active();
	/** @brief Any thread. Whether a hold is keeping the loading menu open. */
	bool MenuHeld();
	/** @brief Render thread, at Present. Whether to skip the present and keep the previous frame on screen. */
	bool PresentsHeld();

	enum class View : std::uint8_t
	{
		Occlusion,
		Shadow,
		Reflection
	};
	/** @brief Any thread. Notes that DCLF cannot draw a view yet. */
	void NoteHeld(View a_view);

	/**
	 * @brief Any thread. A draw family left a draw out of this frame because its program is still building or its texture still
	 * streams in (Family::RefusalLog). A hold waits for it, so a load on an empty shader cache shows the world once the families draw.
	 */
	void NoteLag();

	/**
	 * @brief Render thread. DCLF should draw a_view's views (the shadow maps, the occlusion maps, the reflection faces) this frame but
	 * cannot. During a hold the view is held and the hold waits for it. In a world frame outside a hold it is a tap error (Uncovered): nothing re-enters a hold for it.
	 */
	void NoteUndrawable(View a_view, std::string_view a_why);

	/** @brief Game half, frame start. Starts the hold at the world's first frame under a held menu, and at a map menu that opens or closes. */
	void OnFrameStart();
	/** @brief Render thread, frame end. Judges the hold and ends it once settled. */
	void OnFrameEnd();
	/**
	 * @brief Render thread. The installed publication's sequence and commit frame and its objects still waiting, by reason, as the
	 * hold's release line names them. cs-test's shots log it.
	 */
	std::string DescribeWaiting();
}
