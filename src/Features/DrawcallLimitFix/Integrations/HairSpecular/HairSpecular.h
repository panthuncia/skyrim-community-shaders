#pragma once

// Hair Specular's tangent shift texture (t73) as a frame texture.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>

namespace DCLF::Integrations::HairSpecular
{
	// t73: the tangent shift texture.
	inline constexpr std::uint32_t kTangentShiftRegister = 73;

	Api::Feature Integration();
}
