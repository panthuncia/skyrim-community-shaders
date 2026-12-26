#pragma once

// Water Effects' caustics texture (t65) as a frame texture, for the main view and the reflection's faces.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>

namespace DCLF::Integrations::WaterEffects
{
	// t65: the caustics texture.
	inline constexpr std::uint32_t kCausticsRegister = 65;

	Api::Feature Integration();
}
