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
		void* NoView() { return nullptr; }

		// The volumes while the fog runs and a run wrote them. Prepass runs after the faces' commit, so the faces read last frame's.
		// The shared data turns the volumetric fog off when there are none, so no shader samples the null texture then.
		bool Reads()
		{
			// CS_ORG_FOG_DEBUG=2: the scene renderer's draws get no volume.
			if (ORGExponentialHeightFog::Debug() == 2)
				return false;
			const auto& fog = globals::features::exponentialHeightFog;
			const auto& settings = fog.settings;
			return fog.loaded && settings.enabled && settings.volumetricFogEnabled && settings.volumetricFogExtinctionScale > 0.0f &&
			       ORGExponentialHeightFog::Get().Readable();
		}

		std::string_view LightScatteringId() { return Reads() ? ORGExponentialHeightFog::kNearIntegratedId : std::string_view{}; }

		std::string_view LightScatteringFarId() { return Reads() ? ORGExponentialHeightFog::kFarIntegratedId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "exponential height fog light scattering", .textureRegister = kLightScatteringRegister, .view = &NoView, .graphResources = { ORGExponentialHeightFog::kNearIntegratedId }, .graphId = &LightScatteringId });
			a_context.RegisterFrameTexture({ .name = "exponential height fog far light scattering", .textureRegister = kLightScatteringFarRegister, .view = &NoView, .graphResources = { ORGExponentialHeightFog::kFarIntegratedId }, .graphId = &LightScatteringFarId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "exponential height fog", .install = &Install, .status = [] { return FeatureStatus(globals::features::exponentialHeightFog); } };
	}
}
