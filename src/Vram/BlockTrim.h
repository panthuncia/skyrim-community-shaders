#pragma once

/**
 * @brief CS's instance of ORGModuleServices' empty-block trim (Memory/BlockTrim.h) on the shared video memory target
 * (Vram/Target.h). Over the target, it frees ORG's allocator's empty blocks; the deferred free queue (Native/FreeSlice.h) learns
 * the budget at each check and is drained when its memory alone pushes use past the limit.
 */
namespace Vram::BlockTrim
{
	/** @brief The frame's end, after the host's seal. Render owner. Does nothing without the render graph. */
	void AtFrameEnd();

	/** @brief The game window got the focus (true) or lost it. The next AtFrameEnd checks the budget at once. Any thread. */
	void NotifyFocus(bool a_focused);
}
