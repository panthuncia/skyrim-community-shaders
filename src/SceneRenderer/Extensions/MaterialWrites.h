#pragma once

#include "SceneRenderer/Api/MaterialWrites.h"

#include <cstdint>
#include <vector>

namespace SceneRenderer::Extensions
{
	// Any thread, lock-free. Whether a feature writes every material row's frame variables each frame. If so, texture transforms and
	// those variables belong to no record.
	bool FrameVSVariablePatched();
	void NoteFrameVSVariablePatch();

	// Kept shadow build thread only. Takes every material whose texture transform moved since the last call: that build rewrites rows
	// on events, so it needs every move. Returns true when a full queue dropped moves, and then every material counts as moved.
	bool DrainTransformMoves(std::vector<const RE::BSShaderMaterial*>& a_out);

	struct TransformMoveCounts
	{
		std::uint64_t spilled = 0;  // moves the full queue allocated for
		std::uint64_t dropped = 0;  // moves it did not take
	};
	TransformMoveCounts TransformMoveStats();
}
