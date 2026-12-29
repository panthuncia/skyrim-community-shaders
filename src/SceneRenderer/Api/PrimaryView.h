#pragma once

namespace SceneRenderer::Api
{
	/** @brief The main view at the main pass's engine points. One contribution only. Render thread, once per frame each. */
	struct PrimaryViewContribution
	{
		void (*beforeOpaque)() = nullptr;
		void (*afterOpaque)() = nullptr;
	};
}
