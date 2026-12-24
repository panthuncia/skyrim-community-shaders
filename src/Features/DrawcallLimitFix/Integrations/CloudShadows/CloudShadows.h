#pragma once

// Cloud Shadows' occlusion cubemap (t25) and self-shadowing input (t26) as frame textures.
// The water reflection's faces read t25 too. t26 is always null here.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>

namespace DCLF::Integrations::CloudShadows
{
	// t25: the cloud occlusion cubemap.
	inline constexpr std::uint32_t kCloudOcclusionRegister = 25;
	// t26: the cloud self-shadowing input.
	inline constexpr std::uint32_t kSelfShadowRegister = 26;

	Api::Feature Integration();
}
