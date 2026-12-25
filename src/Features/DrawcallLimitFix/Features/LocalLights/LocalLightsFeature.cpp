// LocalLights feature registration: the light selection and the light volumes.

#include "Features/DrawcallLimitFix/Features/LocalLights/LightContextResources.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalLights.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalShadowLights.h"

#include "Features/DrawcallLimitFix/Integrations/InteriorSun/WindowEntries.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/LightLimitFix.h"
#include "Features/WetnessEffects.h"
#include "Globals.h"
#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Extensions/LightVolumes.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "State.h"

#include <cstring>

namespace DCLF::Features::LocalLights
{
	namespace
	{
		Api::ClassifyInputId lightLimitFix;

		// Without Light Limit Fix the Lighting draws use the frame's point light table. This is fixed for the session.
		bool PointLightsActive()
		{
			return !Extensions::ClassifyInputOn(lightLimitFix);
		}

		void Sample(Api::LightVolumeSink& a_sink)
		{
			const auto localShadows = LocalShadowLights::Sample();
			for (const auto& light : localShadows.lights) {
				for (const auto& volume : light.volumes) {
					Api::LightVolume out;
					out.masks[0] = volume.masks[0];
					out.masks[1] = volume.masks[1];
					out.maskBit = light.maskBit;
					out.affectsLand = light.affectsLand;
					out.sphere[0] = light.center[0];
					out.sphere[1] = light.center[1];
					out.sphere[2] = light.center[2];
					out.sphere[3] = light.radius;
					std::memcpy(out.planes, volume.planes.data(), sizeof(out.planes));
					out.portalContext = light.portalContext;
					a_sink.Put(out);
				}
			}
		}

		// The wetness constants' rain as uploaded, and the window entry maps this frame drew: what the shaders read.
		bool DryFrame() { return !(globals::features::wetnessEffects.uploadedRaining > 0.0f) && !Integrations::InteriorSun::WindowEntries::DrewThisFrame(); }

		// A light's sphere is where its attenuation reaches zero, so past it the light loop skips the light.
		std::optional<std::uint32_t> LeanSpheres(Api::LightSphere* a_out, std::uint32_t a_capacity)
		{
			const auto& lights = globals::features::lightLimitFix;
			const auto& state = *globals::state;
			if (lights.reach.frame != state.frameCount || !lights.reach.bounded || lights.lightsVisualisationDefine || lights.reach.spheres.size() > a_capacity || !DryFrame())
				return std::nullopt;
			for (std::size_t i = 0; i < lights.reach.spheres.size(); ++i) {
				const auto& sphere = lights.reach.spheres[i];
				a_out[i] = { { sphere.x, sphere.y, sphere.z }, sphere.w };
			}
			return static_cast<std::uint32_t>(lights.reach.spheres.size());
		}

		void Install(Api::InstallContext& a_context)
		{
			RegisterLightContexts(a_context);
			// Landscape properties take only the lights that affect land.
			lightLimitFix = a_context.NeedClassifyInput("light limit fix");
			a_context.RegisterLightVolumes({ .name = "local shadow lights",
				.landscapeFlags = kLandscapeFlags,
				.sample = &Sample,
				.leanSpheres = &LeanSpheres,
				.dryFrame = &DryFrame,
				.pointLightsActive = &PointLightsActive,
				.pointLights = &LocalShadowLights::SamplePointLights });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "local lights", .install = &Install };
	}
}
