
#include "Features/DrawcallLimitFix/Diagnostics/Install.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneObservers.h"
#include "SceneRenderer/Observe/Observation.h"

namespace DCLF::Diagnostics
{
	void InstallScene()
	{
#if !defined(CS_NO_DCLF_DIAGNOSTICS)
		// Without CS_DCLF_PARITY the probe is the compatibility monitor's, and runs while the player has that on.
		InstallMirrorParity(!Observe().parity);
#endif
	}
}
