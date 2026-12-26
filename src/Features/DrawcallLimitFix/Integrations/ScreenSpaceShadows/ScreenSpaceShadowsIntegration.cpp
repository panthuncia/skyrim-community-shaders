// Screen Space Shadows: its shadow texture and its local lights' contact shadows, frame textures on its graph path.

#include "Features/DrawcallLimitFix/Integrations/ScreenSpaceShadows/ScreenSpaceShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/ScreenSpaceShadows/LocalContactShadows.h"
#include "Features/ScreenSpaceShadows/ScreenSpaceShadowsPasses.h"

namespace DCLF::Integrations::ScreenSpaceShadows
{
	namespace
	{
		std::string_view LocalContactId()
		{
			return LocalContactShadows::Get().IsActive() ? LocalContactShadows::kTextureId : std::string_view{};
		}

		std::string_view ShadowTextureId()
		{
			return ScreenSpaceShadowsPasses::Get().IsActive() ? ScreenSpaceShadowsPasses::kShadowTextureId : std::string_view{};
		}

		// Both are traced in the drawn view's depth, so they have no view and the faces, which are other views, read null.
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "screen space shadows", .textureRegister = kShadowTextureRegister,
				.graphResources = { ScreenSpaceShadowsPasses::kShadowTextureId }, .graphId = &ShadowTextureId });
			a_context.RegisterFrameTexture({ .name = "local contact shadows", .textureRegister = kLocalContactRegister, .graphResources = { LocalContactShadows::kTextureId }, .graphId = &LocalContactId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "screen space shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::screenSpaceShadows); } };
	}
}
