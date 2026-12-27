#pragma once

#include "SceneRenderer/Scene/Coordinator/State/DependentIndex.h"

// The hidden events: the entries by the nodes on their chain, and the hidden stores announced again at a later capture.
// A private base of Scene::Coordinator. Its functions are declared in Coordinator.h.

namespace SceneRenderer::Scene
{
	struct CoordinatorHidden
	{
		DependentIndex hiddenDependents;  // Tracked::hiddenChain
		struct BatchHidden
		{
			const void* key = nullptr;
			std::uint32_t site = 0;
			bool hidden = false;
			std::uint64_t sequence = 0;  // SceneCapture::NextSequence after the store
		};
		std::vector<BatchHidden> batchHidden;
		/** @brief Hidden events newer than the capture the pass judged by. They are announced again at the first pass with a later capture. Keys only. */
		ankerl::unordered_dense::map<const void*, std::uint64_t> hiddenAhead;
		/** @brief Hidden events on the map's nodes that are ahead of the frame's map value (MapHide). Announced at the first pass with a later capture. Keys only. */
		ankerl::unordered_dense::map<const void*, std::uint64_t> mapAhead;
		bool verdictMapHides = false;  // the map value the verdicts were taken with
		// The map's nodes the entries were marked by, and the category capture that listed them. Keys only.
		ankerl::unordered_dense::set<const void*> mapNodesJudged;
		std::uint64_t mapNodesGeneration = 0;
		// The capture's view root bits and third-person root the verdicts were taken with (FrameGlobals).
		std::uint64_t verdictViewRootBits = 0;
		const void* verdictThirdPersonRoot = nullptr;
	};
}
