// Screen Space Shadows: its shadow texture and its local lights' contact shadows, frame textures on its graph path.

#include "Features/DrawcallLimitFix/Integrations/ScreenSpaceShadows/ScreenSpaceShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/ScreenSpaceShadows/ORGLocalContactShadows.h"
#include "Features/ScreenSpaceShadows/ORGScreenSpaceShadows.h"

namespace DCLF::Integrations::ScreenSpaceShadows
{
	namespace
	{
		std::string_view LocalContactId()
		{
			return ORGLocalContactShadows::Get().IsActive() ? ORGLocalContactShadows::kTextureId : std::string_view{};
		}

		std::string_view ShadowTextureId()
		{
			return ORGScreenSpaceShadows::Get().IsActive() ? ORGScreenSpaceShadows::kShadowTextureId : std::string_view{};
		}

		// Both are traced in the drawn view's depth, so they have no view and the faces, which are other views, read null.
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "screen space shadows", .textureRegister = kShadowTextureRegister,
				.graphResources = { ORGScreenSpaceShadows::kShadowTextureId }, .graphId = &ShadowTextureId });
			a_context.RegisterFrameTexture({ .name = "local contact shadows", .textureRegister = kLocalContactRegister, .graphResources = { ORGLocalContactShadows::kTextureId }, .graphId = &LocalContactId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "screen space shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::screenSpaceShadows); } };
	}
}
