// Water Effects: its caustics texture (t65), a frame texture. The render thread's callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/WaterEffects/WaterEffects.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/WaterEffects.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::WaterEffects
{
	namespace
	{
		// The graph texture has no view. The callback is there so the reflection's faces read the id too.
		void* NoView() { return nullptr; }

		std::string_view CausticsId() { return globals::features::waterEffects.loaded ? ::WaterEffects::kCausticsId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "water effects caustics", .textureRegister = kCausticsRegister, .view = &NoView,
				.graphResources = { ::WaterEffects::kCausticsId }, .graphId = &CausticsId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "water effects", .install = &Install, .status = [] { return FeatureStatus(globals::features::waterEffects); } };
	}
}
