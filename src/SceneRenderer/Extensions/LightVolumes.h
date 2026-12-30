#pragma once

// Without a contribution there are no volumes, no landscape rule and no point light table.

#include "SceneRenderer/Api/LightVolumes.h"

#include <cstdint>
#include <vector>

namespace SceneRenderer::Extensions
{
	const Api::LightVolumesContribution& LightVolumes();
	// Render thread, once per colour commit.
	void SampleLightVolumes(std::vector<Draws::GpuShadowVolume>& a_out);
	// Whether Lighting draws read the point light table.
	bool PointLightsActive();
	// Render thread, per commit while PointLightsActive. Returns how many it wrote.
	std::uint32_t SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity);
}
