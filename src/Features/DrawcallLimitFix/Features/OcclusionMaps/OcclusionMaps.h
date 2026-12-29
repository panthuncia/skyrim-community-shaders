#pragma once

// Skylighting's sky occlusion map and the precipitation occlusion mask (render mode 0x1C), drawn in the shadow epoch in the engine's
// place. With Skylighting loaded it drives both maps. Without it the shell drives the mask (RenderPrecipitationAtShadowMaps).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/Api/ShadowViews.h"

#include <cstdint>

namespace DCLF::Features::OcclusionMaps
{
	// The install checks these against Core's.
	inline constexpr std::uint8_t kSetOccluderSky = 1u << 2;            // Skylighting's occlusion map
	inline constexpr std::uint8_t kSetOccluderPrecipitation = 1u << 3;  // the precipitation occlusion mask
	inline constexpr std::uint32_t kViewSkyOccluder = 1u << 5;
	inline constexpr std::uint32_t kViewPrecipOccluder = 1u << 6;

	Api::Feature Feature();

	// Each copies its engine or Skylighting technique's filter.
	std::uint32_t SkylightingTechnique(const Api::OccluderLeaf& a_leaf);
	std::uint32_t PrecipitationTechnique(const Api::OccluderLeaf& a_leaf);
	std::uint32_t EnginePrecipitationTechnique(const Api::OccluderLeaf& a_leaf);
	void PrecipitationCamera(Api::OcclusionCamera& a_camera);
	void SkyCamera(Api::OcclusionCamera& a_camera);

	void RegisterReport(Api::InstallContext& a_context);
}
