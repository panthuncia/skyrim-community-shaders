// Exponential Height Fog: its light scattering volumes (t19 near, t22 far) as frame textures. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/ExponentialHeightFog/ExponentialHeightFog.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/ExponentialHeightFog.h"
#include "Features/ExponentialHeightFog/ORGExponentialHeightFog.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::ExponentialHeightFog
{
	namespace
	{
		// The views Prepass binds at t19 and t22. Prepass runs after the faces' commit, so the faces read last frame's volumes,
		// or the previous textures while Prepass remakes them on a grid change. Null without the feature or volumes.
		bool Binds()
		{
			// CS_ORG_FOG_DEBUG=6: the scene renderer's draws get no volume.
			if (ORGExponentialHeightFog::Debug() == 6)
				return false;
			const auto& fog = globals::features::exponentialHeightFog;
			const auto& settings = fog.settings;
			return fog.loaded && settings.enabled && settings.volumetricFogEnabled && settings.volumetricFogExtinctionScale > 0.0f;
		}

		void* LightScatteringView()
		{
			return Binds() ? globals::features::exponentialHeightFog.IntegratedLightScatteringView() : nullptr;
		}

		void* LightScatteringFarView()
		{
			return Binds() ? globals::features::exponentialHeightFog.IntegratedLightScatteringFarView() : nullptr;
		}

		// In graph mode the view is the current version's export while a run wrote it. The commit then reads the published id,
		// and null otherwise. The shared data turns the volumetric fog off when the view is null, so no shader samples it then.
		std::string_view LightScatteringId()
		{
			return LightScatteringView() ? ORGExponentialHeightFog::kNearIntegratedId : std::string_view{};
		}

		std::string_view LightScatteringFarId()
		{
			return LightScatteringFarView() ? ORGExponentialHeightFog::kFarIntegratedId : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "exponential height fog light scattering", .textureRegister = kLightScatteringRegister,
				.view = &LightScatteringView, .graphResources = { ORGExponentialHeightFog::kNearIntegratedId },
				.graphId = &LightScatteringId });
			a_context.RegisterFrameTexture({ .name = "exponential height fog far light scattering", .textureRegister = kLightScatteringFarRegister,
				.view = &LightScatteringFarView, .graphResources = { ORGExponentialHeightFog::kFarIntegratedId },
				.graphId = &LightScatteringFarId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "exponential height fog", .install = &Install, .status = [] { return FeatureStatus(globals::features::exponentialHeightFog); } };
	}
}
