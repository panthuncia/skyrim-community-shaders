#pragma once

// Wetness Effects' precipitation occlusion map (t70), the engine's depth target, as a frame texture.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>

namespace DCLF::Integrations::WetnessEffects
{
	// t70: the precipitation occlusion map.
	inline constexpr std::uint32_t kPrecipitationOcclusionRegister = 70;

	Api::Feature Integration();
}
