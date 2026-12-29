#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/WaterEffects.h"

namespace DCLF::Integrations::WaterEffects
{
	namespace
	{
		std::string_view CausticsId() { return globals::features::waterEffects.loaded ? ::WaterEffects::kCausticsId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "water effects caustics", .textureRegister = 65, .faces = true, .graphResources = { ::WaterEffects::kCausticsId }, .graphId = &CausticsId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "water effects", .install = &Install, .status = [] { return FeatureStatus(globals::features::waterEffects); } };
	}
}
