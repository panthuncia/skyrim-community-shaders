#pragma once

// While Light Limit Fix is loaded, a Lighting draw reads its clustered lights and StrictLightData (PS b3), whose only per-object value in
// the main pass is the room index.

#include <cstdint>

namespace DCLF::Integrations::LightLimitFix
{
	// The room index in the object record's first word, -1 outside rooms.
	inline constexpr std::uint32_t kRoomRecordWord = 0;
}
