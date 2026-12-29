#pragma once

// Joins the core in src/TextureStreaming, which knows nothing of DCLF, to DCLF: window builds as graph work, the swaps into material bindings,
// and the demand. All but the feedback pass run on the streaming worker's low-priority thread.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <string>

namespace DCLF::Features::Streaming
{
	Api::Feature Feature();

	/** @brief CS_DCLF_STATS: the window builds since the last call as a log line, empty with none. */
	std::string TakeWindowTimes();
}
