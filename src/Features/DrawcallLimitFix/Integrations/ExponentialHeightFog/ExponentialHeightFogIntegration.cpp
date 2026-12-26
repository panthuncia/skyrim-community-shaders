// Exponential Height Fog: its light scattering volumes (t19 near, t22 far) as frame textures. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/ExponentialHeightFog/ExponentialHeightFog.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/ExponentialHeightFog/ExponentialHeightFogPasses.h"

#include <Render/Runtime/NullViews.h>

namespace DCLF::Integrations::ExponentialHeightFog
{
	namespace
	{
		// The volumes while the fog runs and a run wrote them. Prepass runs after the faces' commit, so the faces read last frame's.
		// The shared data turns the volumetric fog off when there are none, so no shader samples the null texture then.
		bool Reads()
		{
			// CS_ORG_FOG_DEBUG=2: the scene renderer's draws get no volume.
			return ExponentialHeightFogPasses::Debug() != 2 && ExponentialHeightFogPasses::Get().Readable();
		}

		std::string_view LightScatteringId() { return Reads() ? ExponentialHeightFogPasses::kNearIntegratedId : std::string_view{}; }

		std::string_view LightScatteringFarId() { return Reads() ? ExponentialHeightFogPasses::kFarIntegratedId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "exponential height fog light scattering", .textureRegister = kLightScatteringRegister, .faces = true, .graphResources = { ExponentialHeightFogPasses::kNearIntegratedId }, .graphId = &LightScatteringId, .declared = org::runtime::NullViewKind::Texture3D });
			a_context.RegisterFrameTexture({ .name = "exponential height fog far light scattering", .textureRegister = kLightScatteringFarRegister, .faces = true, .graphResources = { ExponentialHeightFogPasses::kFarIntegratedId }, .graphId = &LightScatteringFarId, .declared = org::runtime::NullViewKind::Texture3D });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "exponential height fog", .install = &Install, .status = [] { return FeatureStatus(globals::features::exponentialHeightFog); } };
	}
}
