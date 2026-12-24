// Wetness Effects: the precipitation occlusion map (t70), a frame texture. The render thread's callback reads the feature live.

#include "Features/DrawcallLimitFix/Integrations/WetnessEffects/WetnessEffects.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/WetnessEffects.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::WetnessEffects
{
	namespace
	{
		constexpr std::string_view kOcclusionId = "Engine::Depth::kPRECIPITATION_OCCLUSION_MAP";

		std::string_view OcclusionId() { return globals::features::wetnessEffects.loaded ? kOcclusionId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			// The game owns the map. No view: only the main view's draws read it, and the reflection's faces read null.
			a_context.RegisterFrameTexture({ .name = "precipitation occlusion", .textureRegister = kPrecipitationOcclusionRegister,
				.graphResources = { kOcclusionId }, .graphId = &OcclusionId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "wetness effects", .install = &Install, .status = [] { return FeatureStatus(globals::features::wetnessEffects); } };
	}
}
