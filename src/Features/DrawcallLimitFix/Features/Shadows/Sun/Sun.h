#pragma once

// Shadows/Sun: the sun's shadow views, drawn by the shadow epoch. Registers the Sun source, whose cascades and full-frustum planes the
// caster selection records into a board (SunViews.h), and the sun shadow's light record (t98). Included by the feature's sources and
// Features/Manifest.cpp only.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>

namespace DCLF::Features::Shadows::Sun
{
	// t98: DirectionalShadowLights, one Deferred::DirectionalShadowLightData.
	inline constexpr std::uint32_t kShadowLightRegister = 98;

	Api::Feature Feature();
}
