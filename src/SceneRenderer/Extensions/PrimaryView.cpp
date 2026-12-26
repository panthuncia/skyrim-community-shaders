// The primary view's entry.

#include "SceneRenderer/Extensions/PrimaryView.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only during InstallFeatures, before DCLF's threads exist. Read-only after.
		Api::PrimaryViewContribution resolved;
		bool registered = false;
	}

	void ResolvePrimaryView(const Api::PrimaryViewContribution& a_registered)
	{
		if (!a_registered.beforeOpaque)
			return;
		resolved = a_registered;
		registered = true;
	}

	const Api::PrimaryViewContribution* PrimaryView() { return registered ? &resolved : nullptr; }
}
