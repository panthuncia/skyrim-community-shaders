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
		// Prepass writes the volumes after the faces' commit, so the faces read last frame's. The shared data turns the volumetric fog off
		// while there are none, so no shader samples the null texture.
		bool Reads()
		{
			return ExponentialHeightFogPasses::Get().Readable();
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
