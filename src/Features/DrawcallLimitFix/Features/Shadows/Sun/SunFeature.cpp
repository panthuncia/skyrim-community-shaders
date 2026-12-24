// Shadows/Sun: the Sun source and the sun volume, from the board SunViews fills.

#include "Features/DrawcallLimitFix/Features/Shadows/Sun/Sun.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Sun/SunViews.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include "Deferred.h"

namespace DCLF::Features::Shadows::Sun
{
	namespace
	{
		std::span<const std::byte> ShadowLight()
		{
			return std::as_bytes(std::span(&Deferred::LastDirectionalShadowLightData(), 1));
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Sun, .camera = &SunCamera });
			a_context.RegisterSunVolume({ .name = "sun views", .cascades = &SampleSunCascades, .entryPlanes = &SampleSunEntryPlanes });
			a_context.RegisterFrameData({ .name = "directional shadow light", .textureRegister = kShadowLightRegister,
				.stride = sizeof(Deferred::DirectionalShadowLightData), .elements = 1, .contents = &ShadowLight });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "sun shadows", .install = &Install };
	}
}
