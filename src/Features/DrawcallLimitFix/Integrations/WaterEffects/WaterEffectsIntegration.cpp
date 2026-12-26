// Water Effects: its caustics texture (t65), a frame texture. The render thread's callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/WaterEffects/WaterEffects.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/WaterEffects.h"

namespace DCLF::Integrations::WaterEffects
{
	namespace
	{
		std::string_view CausticsId() { return globals::features::waterEffects.loaded ? ::WaterEffects::kCausticsId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "water effects caustics", .textureRegister = kCausticsRegister, .graphResources = { ::WaterEffects::kCausticsId }, .graphId = &CausticsId, .facesReadGraphId = true });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "water effects", .install = &Install, .status = [] { return FeatureStatus(globals::features::waterEffects); } };
	}
}
