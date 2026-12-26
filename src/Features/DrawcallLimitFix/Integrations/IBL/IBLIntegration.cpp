// Image Based Lighting: its SH (t76, t77) and static cubemaps (t78, t79) as frame textures. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/IBL/IBL.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/IBL.h"
#include "Features/IBL/IBLPasses.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::IBL
{
	namespace
	{
		// The SH is read unless IBL is off for the scene. Then the textures are null, and the shared data turns IBL off, so no shader samples them.
		bool ShBinds()
		{
			const auto& ibl = globals::features::ibl;
			return ibl.loaded && !ibl.IsDisabledForCurrentScene();
		}

		template <const std::string_view& Id>
		std::string_view ShId()
		{
			return ShBinds() ? Id : std::string_view{};
		}

		// Set, so the reflection's faces read the ids too.
		void* NoView() { return nullptr; }

		template <const std::string_view& Id>
		std::string_view StaticId()
		{
			return globals::features::ibl.loaded ? Id : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "ibl environment", .textureRegister = kEnvironmentRegister, .view = &NoView, .graphResources = { IBLPasses::kEnvId }, .graphId = &ShId<IBLPasses::kEnvId> });
			a_context.RegisterFrameTexture({ .name = "ibl sky", .textureRegister = kSkyRegister, .view = &NoView, .graphResources = { IBLPasses::kSkyId }, .graphId = &ShId<IBLPasses::kSkyId> });
			a_context.RegisterFrameTexture({ .name = "ibl static diffuse", .textureRegister = kStaticDiffuseRegister,
				.view = &NoView, .graphResources = { ::IBL::kStaticDiffuseId }, .graphId = &StaticId<::IBL::kStaticDiffuseId> });
			a_context.RegisterFrameTexture({ .name = "ibl static specular", .textureRegister = kStaticSpecularRegister,
				.view = &NoView, .graphResources = { ::IBL::kStaticSpecularId }, .graphId = &StaticId<::IBL::kStaticSpecularId> });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "image based lighting", .install = &Install, .status = [] { return FeatureStatus(globals::features::ibl); } };
	}
}
