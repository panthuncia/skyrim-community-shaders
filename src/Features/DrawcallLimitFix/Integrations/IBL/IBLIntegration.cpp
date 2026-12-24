// Image Based Lighting: its SH (t76, t77) and static cubemaps (t78, t79) as frame textures. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/IBL/IBL.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/IBL.h"
#include "Features/IBL/ORGIBL.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::IBL
{
	namespace
	{
		// The SH Prepass binds at t76 and t77 unless IBL is off for the scene. They are persistent textures made at setup.
		// Off for the scene they are null, and the shared data turns IBL off, so no shader samples them.
		bool ShBinds()
		{
			const auto& ibl = globals::features::ibl;
			return ibl.loaded && !ibl.IsDisabledForCurrentScene();
		}

		template <ID3D11ShaderResourceView* (::IBL::*View)() const>
		void* ShView()
		{
			return ShBinds() ? (globals::features::ibl.*View)() : nullptr;
		}

		// The static cubemaps are graph textures without views. The callback is there so the reflection's faces read the ids too.
		void* NoView() { return nullptr; }

		template <const std::string_view& Id>
		std::string_view StaticId()
		{
			return globals::features::ibl.loaded ? Id : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			// In graph mode the SH views are the graph's exports, so commits read them ordered after the projection at the Prepass anchor.
			a_context.RegisterFrameTexture({ .name = "ibl environment", .textureRegister = kEnvironmentRegister, .view = &ShView<&::IBL::EnvIBLSRV>,
				.graphResources = { ORGIBL::kEnvId } });
			a_context.RegisterFrameTexture({ .name = "ibl sky", .textureRegister = kSkyRegister, .view = &ShView<&::IBL::SkyIBLSRV>,
				.graphResources = { ORGIBL::kSkyId } });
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
