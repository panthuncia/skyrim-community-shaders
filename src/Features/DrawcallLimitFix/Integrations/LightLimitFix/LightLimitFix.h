#pragma once

// While Light Limit Fix is loaded, a Lighting draw reads its clustered lights and StrictLightData (PS b3), whose only per-object value in
// the main pass is the room index.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>

namespace DCLF::Integrations::LightLimitFix
{
	// t35-t37: its lights, light index list and light grid.
	inline constexpr std::uint32_t kLightsRegister = 35;
	inline constexpr std::uint32_t kLocalShadowDataRegister = 102;
	inline constexpr std::uint32_t kLocalShadowMapsRegister = 103;
	// The room index in the object record's first word, -1 outside rooms.
	inline constexpr std::uint32_t kRoomRecordWord = 0;
	inline constexpr std::int32_t kNoRoom = -1;

	Api::Feature Integration();
}
