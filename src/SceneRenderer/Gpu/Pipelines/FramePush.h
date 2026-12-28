#pragma once

#include <cstdint>

// Which constant buffer registers a pass gives for all its draws, and the push blocks' bindings. Without other includes, so
// FrameSource.cpp and its test build alone.
namespace SceneRenderer
{
	/**
	 * @brief Registers whose block is the same for every draw of a pass (the pass-wide blocks), VS registers ascending, then PS.
	 * Shaders read them through uniform buffer views (FrameBlockViews), in this order.
	 */
	inline constexpr std::uint32_t kFramePushVS = (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 11) | (1u << 12) | (1u << 13);
	// Every frame block that is not per draw (Extensions kCorePerDrawVS/PS and the features' per-draw registers): PS b7 is Advanced
	// Skin's per-geometry block and PS b11 the alpha test reference.
	inline constexpr std::uint32_t kFramePushPS = (1u << 3) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 12) | (1u << 13);
	inline constexpr std::uint32_t kFramePushBinding = 191;
	// The draw's push range, pushed once per call for plain indirect draws.
	inline constexpr std::uint32_t kDrawPushBinding = 190;
}
