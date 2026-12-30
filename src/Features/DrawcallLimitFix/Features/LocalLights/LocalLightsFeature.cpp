#include "Features/DrawcallLimitFix/Features/LocalLights/LightContextResources.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalLights.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalShadowLights.h"

#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Api/LightVolumes.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"

#include <algorithm>
#include <cstring>

namespace DCLF::Features::LocalLights
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			RegisterLightContexts(a_context);
		}
	}

	Api::Feature Feature()
	{
		return { .name = "local lights", .install = &Install };
	}
}

namespace SceneRenderer::Api
{
	std::uint64_t LandscapeLightFlags() { return DCLF::Features::LocalLights::kLandscapeFlags; }

	void SampleLightVolumes(std::vector<Draws::GpuShadowVolume>& a_out)
	{
		const auto localShadows = DCLF::LocalShadowLights::Sample();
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

	// Without Light Limit Fix the Lighting draws use the frame's point light table.
	bool PointLightsActive() { return !Extensions::ClassifyInputOn(ClassifyInput::LightLimitFix); }

	std::uint32_t SamplePointLights(PointLight* a_out, std::uint32_t a_capacity) { return DCLF::LocalShadowLights::SamplePointLights(a_out, a_capacity); }
}
