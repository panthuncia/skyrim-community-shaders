#pragma once

#include "SceneRenderer/Api/PrimaryView.h"

namespace SceneRenderer::Extensions
{
	// Null without a contribution: FrameDriver's main pass points then do only Core's bookkeeping.
	const Api::PrimaryViewContribution* PrimaryView();
}
