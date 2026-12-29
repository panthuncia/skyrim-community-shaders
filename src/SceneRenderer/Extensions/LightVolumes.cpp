#include "SceneRenderer/Extensions/LightVolumes.h"
#include "SceneRenderer/Render/Internal.h"

#include <algorithm>
#include <cstring>

namespace SceneRenderer::Api
{
	void LightVolumeSink::Put(const LightVolume& a_volume)
	{
		auto& volume = out.emplace_back();
		volume.masks[0] = a_volume.masks[0];
		volume.masks[1] = a_volume.masks[1];
		volume.maskBit = a_volume.maskBit;
		volume.affectsLand = a_volume.affectsLand ? 1u : 0u;
		std::memcpy(volume.sphere, a_volume.sphere, sizeof(volume.sphere));
		std::memcpy(volume.planes, a_volume.planes, sizeof(volume.planes));
		volume.portalContext = a_volume.portalContext;
		volume.padding[0] = volume.padding[1] = volume.padding[2] = 0;
	}
}

namespace SceneRenderer::Extensions
{
	static_assert(sizeof(Api::LightVolume::sphere) == sizeof(Draws::GpuShadowVolume::sphere) &&
				  sizeof(Api::LightVolume::planes) == sizeof(Draws::GpuShadowVolume::planes));

	void SampleLightVolumes(Api::LightVolumeSink& a_sink)
	{
		if (const auto sample = LightVolumes().sample)
			sample(a_sink);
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
