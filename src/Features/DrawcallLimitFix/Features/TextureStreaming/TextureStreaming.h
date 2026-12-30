#pragma once

// Joins the core in src/TextureStreaming, which knows nothing of DCLF, to DCLF: window builds as graph work, the swaps into material bindings,
// and the demand. All but the feedback pass run on the streaming worker's low-priority thread.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Streaming
{
	Api::Feature Feature();

	/** @brief A test's: logs how many material views draw their shell's current window, and samples of those that do not. */
	void ReportBindings();
}
