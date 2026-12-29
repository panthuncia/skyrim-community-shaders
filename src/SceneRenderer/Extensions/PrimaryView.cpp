
#include "SceneRenderer/Extensions/PrimaryView.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only during InstallFeatures.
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
