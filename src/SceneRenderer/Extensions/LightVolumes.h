#pragma once

// Without a contribution there are no volumes, no landscape rule and no point light table.

#include "SceneRenderer/Api/LightVolumes.h"

#include <cstdint>
#include <string>
#include <vector>

namespace SceneRenderer::Draws
{
	struct GpuShadowVolume;
}

namespace SceneRenderer::Api
{
	// One GpuShadowVolume per put, in order.
	class LightVolumeSink
	{
	public:
		explicit LightVolumeSink(std::vector<Draws::GpuShadowVolume>& a_out) :
			out(a_out) {}

		void Put(const LightVolume& a_volume);

	private:
		std::vector<Draws::GpuShadowVolume>& out;
	};
}

namespace SceneRenderer::Extensions
{
	struct LightVolumesEntry
	{
		bool registered = false;
		std::string name;
		std::uint64_t landscapeFlags = 0;  // properties that take only affectsLand volumes
		decltype(Api::LightVolumesContribution::sample) sample = nullptr;
		decltype(Api::LightVolumesContribution::pointLightsActive) pointLightsActive = nullptr;
		decltype(Api::LightVolumesContribution::pointLights) pointLights = nullptr;
	};

	void ResolveLightVolumes(const Api::LightVolumesContribution& a_registered);
	const LightVolumesEntry& LightVolumes();
	// Render thread, once per colour commit.
	void SampleLightVolumes(Api::LightVolumeSink& a_sink);
	// Whether Lighting draws read the point light table.
	bool PointLightsActive();
	// Render thread, per commit while PointLightsActive. Returns how many it wrote.
	std::uint32_t SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity);
}
