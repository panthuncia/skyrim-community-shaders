// The shadow epochs' entry.

#include "SceneRenderer/Extensions/ShadowEpochs.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only during InstallFeatures, before DCLF's threads exist. Read-only after.
		Api::ShadowEpochsContribution shadowEpochs;
		bool shadowEpochsRegistered = false;
	}

	void ResolveShadowEpochs(const Api::ShadowEpochsContribution& a_registered)
	{
		if (!a_registered.afterShadowMaps)
			return;
		shadowEpochs = a_registered;
		shadowEpochsRegistered = true;
	}

	const Api::ShadowEpochsContribution* ShadowEpochs() { return shadowEpochsRegistered ? &shadowEpochs : nullptr; }
}
