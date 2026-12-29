#include "Features/DrawcallLimitFix/Integrations/VolumetricShadows/VolumetricShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/VolumetricShadows.h"
#include "Features/VolumetricShadows/VolumetricShadowsPasses.h"

namespace DCLF::Integrations::VolumetricShadows
{
	namespace
	{
		// The map as the last shadow mask left it. The faces' commit comes before this frame's mask, so they read the last frame's shadows.
		std::string_view SharedShadowMapId()
		{
			const auto& shadows = globals::features::volumetricShadows;
			return shadows.loaded && shadows.sharedShadowMapWritten ? VolumetricShadowsPasses::kShadowCopyId : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "volumetric shadows shadow map", .textureRegister = kSharedShadowMapRegister, .faces = true, .graphResources = { VolumetricShadowsPasses::kShadowCopyId }, .graphId = &SharedShadowMapId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "volumetric shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::volumetricShadows); } };
	}
}
