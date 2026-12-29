#pragma once

#include "SceneRenderer/Api/ShadowEpochs.h"

namespace SceneRenderer::Extensions
{
	void ResolveShadowEpochs(const Api::ShadowEpochsContribution& a_registered);
	// Null without a contribution: FrameDriver's shadow points then do only Core's bookkeeping, and no shadow view is drawn.
	const Api::ShadowEpochsContribution* ShadowEpochs();
}
