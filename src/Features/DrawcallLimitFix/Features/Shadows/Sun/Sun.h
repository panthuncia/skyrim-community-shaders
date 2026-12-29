#pragma once

// The Sun shadow source, whose cascades and full-frustum planes the caster selection records (SunViews.h), and the sun shadow's light record.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>

namespace DCLF::Features::Shadows::Sun
{
	// t98: DirectionalShadowLights, one Deferred::DirectionalShadowLightData.
	inline constexpr std::uint32_t kShadowLightRegister = 98;

	Api::Feature Feature();
}
