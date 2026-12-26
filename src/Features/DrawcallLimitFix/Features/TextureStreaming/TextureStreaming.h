#pragma once

// Texture streaming's part in DCLF. The core in src/TextureStreaming knows nothing of DCLF. This adds window builds as graph work,
// the swaps into material bindings, and the demand from scene bounds plus shader feedback. All but the feedback pass run on the
// streaming worker's low-priority thread.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <string>

namespace DCLF::Features::Streaming
{
	Api::Feature Feature();

	/** @brief CS_DCLF_STATS: the window builds since the last call, base windows and the others apart, as a log line. Empty with none. */
	std::string TakeWindowTimes();
}
