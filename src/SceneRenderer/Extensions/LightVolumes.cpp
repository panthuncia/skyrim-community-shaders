#include "SceneRenderer/Extensions/LightVolumes.h"

#include <algorithm>

namespace SceneRenderer::Extensions
{
	void SampleLightVolumes(std::vector<Draws::GpuShadowVolume>& a_out)
	{
		if (const auto sample = LightVolumes().sample)
			sample(a_out);
	}

	bool PointLightsActive()
	{
		const auto active = LightVolumes().pointLightsActive;
		return active && active();
	}

	std::uint32_t SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity)
	{
		const auto pointLights = LightVolumes().pointLights;
		return pointLights ? std::min(pointLights(a_out, a_capacity), a_capacity) : 0u;
	}
}
