#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/CameraLatencyFix.h"
#	include "Features/DrawcallLimitFix/Features/RayScene/RayScene.h"
#	include "Features/ExtendedMaterials.h"
#	include "Features/PhysicalSky.h"
#	include "Features/RenderDoc.h"
#	include "Globals.h"
#	include "RenderGraph/Native/Native.h"

namespace Testing::Providers
{
	void Register()
	{
		RegisterBink();
		RegisterUpscaling();
		RegisterImageSpace();
		RegisterPhysics();
		if (globals::features::cameraLatencyFix.loaded && RenderGraph::Engine::Native::Requested())
			RegisterCameraLatencyFix();
		if (globals::features::extendedMaterials.loaded)
			RegisterExtendedMaterials();
		if (globals::features::physicalSky.loaded)
			RegisterPhysicalSky();
		if (DCLF::Features::RayScene::Verifying())
			RegisterRayScene();
		if (RenderDoc::GetSingleton()->IsAvailable())
			RegisterRenderDoc();
	}
}

#endif
