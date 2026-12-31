#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <array>
#include <cstdint>

namespace RE
{
	class BSShadowDirectionalLight;
	class NiCamera;
}

namespace Snapshot
{
	struct CameraView;
}

namespace DCLF::Features::Shadows::Sun
{
	struct SunFrame;
	struct SunInputs;
}

namespace DCLF::Features::Shadows::Native
{
	/** @brief A cascade's held extent, while the fit holds cascades. */
	struct HeldBox
	{
		bool valid = false;
		float halfX = 0.0f, halfY = 0.0f;
	};
	using HeldBoxes = std::array<HeldBox, 3>;

	/**
	 * @brief Fits the sun's cascades to a_view, of which it reads the position, rotation and frustum, by the engine's rules. The game side
	 * fits them to the world camera and the render side to the camera it draws with, which late look and the presentation blend turn and
	 * move away from that one. Reads only its arguments; a_held is the caller's from its last fit. Leaves sceneFrame unset.
	 */
	Sun::SunFrame FitSun(const Sun::SunInputs& a_inputs, const Snapshot::CameraView& a_view, HeldBoxes& a_held);

	/**
	 * @brief Port of BSShadowDirectionalLight::UpdateCamera (vtable slot 0x10; AE 108496, SE 101499), which fits the sun's cascades to
	 * a_viewCamera and writes the same fields in place. With a_hold, which the engine doesn't have, the cascades keep their extents and move
	 * by whole texels of them. Game side.
	 * @param a_out The fit. Left as it was when the light is hidden, where the engine does nothing either.
	 * @return Whether it fitted.
	 */
	bool UpdateSunCamera(RE::BSShadowDirectionalLight& a_light, const RE::NiCamera& a_viewCamera, bool a_hold, Sun::SunFrame& a_out);
}
