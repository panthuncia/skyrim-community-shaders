// Volumetric Shadows: its shared shadow map (t18), a frame texture. The render thread's callback reads the feature live.

#include "Features/DrawcallLimitFix/Integrations/VolumetricShadows/VolumetricShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/VolumetricShadows.h"
#include "Features/VolumetricShadows/VolumetricShadowsPasses.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::VolumetricShadows
{
	namespace
	{
		void* NoView() { return nullptr; }

		// The shared map while the last shadow mask was drawn with directional shadows. At the faces' commit it still holds the last frame's
		// shadows, since it precedes this frame's mask.
		std::string_view SharedShadowMapId()
		{
			const auto& shadows = globals::features::volumetricShadows;
			return shadows.loaded && shadows.sharedShadowMapWritten ? VolumetricShadowsPasses::kShadowCopyId : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "volumetric shadows shadow map", .textureRegister = kSharedShadowMapRegister, .view = &NoView, .graphResources = { VolumetricShadowsPasses::kShadowCopyId }, .graphId = &SharedShadowMapId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "volumetric shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::volumetricShadows); } };
	}
}
