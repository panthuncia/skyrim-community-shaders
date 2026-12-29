#pragma once

// Frames whose camera jumped further than the visibility readback's latency can follow. Every owned root then counts as visible until a
// batch of the cut's frame or later is decoded (IndirectDraws::NoteCameraCut).

namespace SceneRenderer::CameraCuts
{
	/** @brief The game half, at the frame's start. */
	void NoteUpdate();
	/** @brief The render half, at its start. The drawn camera follows the late look. */
	void NoteDrawn();
}
