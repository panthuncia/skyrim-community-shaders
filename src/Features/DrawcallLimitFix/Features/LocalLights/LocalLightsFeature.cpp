#include "Features/DrawcallLimitFix/Features/LocalLights/LightContextResources.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalLights.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalShadowLights.h"

#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Extensions/LightVolumes.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"

#include <algorithm>
#include <cstring>

namespace DCLF::Features::LocalLights
{
	namespace
	{
		// Without Light Limit Fix the Lighting draws use the frame's point light table. Fixed for the session.
		bool PointLightsActive()
		{
			return !Extensions::ClassifyInputOn(Api::ClassifyInput::LightLimitFix);
		}

		void Sample(std::vector<Draws::GpuShadowVolume>& a_out)
		{
			const auto localShadows = LocalShadowLights::Sample();
			for (const auto& light : localShadows.lights) {
				for (const auto& volume : light.volumes) {
					auto& out = a_out.emplace_back();
					out.masks[0] = volume.mask;
					out.maskBit = light.maskBit;
					out.affectsLand = light.affectsLand ? 1u : 0u;
					std::ranges::copy(light.center, out.sphere);
					out.sphere[3] = light.radius;
					std::memcpy(out.planes, volume.planes.data(), sizeof(volume.planes));
					out.portalContext = light.portalContext;
				}
			}
		}

		void Install(Api::InstallContext& a_context)
		{
			RegisterLightContexts(a_context);
			a_context.RegisterLightVolumes({ .name = "local shadow lights",
				.landscapeFlags = kLandscapeFlags,
				.sample = &Sample,
				.pointLightsActive = &PointLightsActive,
				.pointLights = &LocalShadowLights::SamplePointLights });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "local lights", .install = &Install };
	}
}
