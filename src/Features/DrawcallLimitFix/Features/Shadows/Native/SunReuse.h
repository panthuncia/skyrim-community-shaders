#pragma once

#include "Features/DrawcallLimitFix/Features/Shadows/Native/SunCamera.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Sun/SunViews.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <array>
#include <cstdint>

namespace DCLF::Features::Shadows::Native
{
	/** @brief What ReuseSun decided for each cascade. With neither flag the cascade is drawn as RefitSun left it. */
	struct SunReuse
	{
		std::array<bool, 3> placed{};  // drawn this frame, into a wider box that later frames may reuse
		std::array<bool, 3> reused{};  // not drawn: its map keeps an earlier frame's draw

		bool Any() const { return placed[1] || placed[2] || reused[1] || reused[2]; }
	};

	/**
	 * @brief How many render frames a cascade's map may be reused, nearest cascade first. It bounds how far a moving caster's shadow lags.
	 * A map that runs out while another is drawn waits one frame more.
	 */
	inline constexpr std::array<std::uint32_t, 3> kSunReuseFrames{ 0, 8, 16 };

	/**
	 * @brief Decides which of the sun's cascades this render frame draws. Render side, once a frame. A far cascade is drawn into a
	 * texel-snapped square a little wider than its slice's bounding sphere, and the map is then reused, with the camera and light transform
	 * it was drawn with, while it holds the drawn camera's slice.
	 *
	 * A sun that turned by about a texel, a map whose draw was not submitted, a new sun light, the start of the volumetric
	 * copies, a load and a teleport draw it again.
	 * Interiors reuse nothing: Interior Sun's window entry maps belong to one frame's draw (WindowEntries.cpp), so a kept map would lose
	 * its windows.
	 * @param a_board The frame's board, refitted to a_drawn. The cascades the result names are rewritten, and so are their a_transforms.
	 * @param a_copies The sun also draws its cascades' volumetric lighting copies, which are reused with the maps.
	 */
	SunReuse ReuseSun(const RE::BSShadowLight* a_light, const Snapshot::CameraView& a_drawn, Sun::SunFrame& a_board, CascadeTransforms& a_transforms,
		std::uint32_t a_transformCount, bool a_copies);

	/** @brief For a frame without a sun fit: every cascade is drawn again when the sun returns. Render side. */
	void ForgetSunMaps();
}
