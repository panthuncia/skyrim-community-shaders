#pragma once

// Screen Space Shadows' shadow texture (t45) and local contact shadows (t21) as frame textures, read by their graph ids
// while its passes run.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>

namespace DCLF::Integrations::ScreenSpaceShadows
{
	// t45: the shadow texture.
	inline constexpr std::uint32_t kShadowTextureRegister = 45;

	// The contact shadows of Light Limit Fix's lights.
	inline constexpr std::uint32_t kLocalContactRegister = 21;

	Api::Feature Integration();
}
