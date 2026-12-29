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
}

namespace DCLF::Features::Shadows::Native
{
	/**
	 * @brief Port of BSShadowDirectionalLight::UpdateCamera (vtable slot 0x10; AE 108496, SE 101499), which fits the sun's cascades to
	 * a_viewCamera and writes the same fields in place. With a_hold, which the engine doesn't have, the cascades keep their extents and move
	 * by whole texels of them.
	 */
	void UpdateSunCamera(RE::BSShadowDirectionalLight& a_light, const RE::NiCamera& a_viewCamera, bool a_hold);

	/** @brief The view's far clamp and the cascades' map size, engine globals the render side must not read. Game side. */
	void ReadSunFitGlobals(float& a_viewShadowDistance, std::uint32_t& a_resolution);

	/** @brief The sun cascades' light transforms (row-major), by descriptor. */
	using CascadeTransforms = std::array<std::array<float, 16>, 3>;

	struct SunRefit
	{
		bool refitted = false;         // a_board was written
		bool same = false;             // the drawn camera is the fitted one
		std::uint32_t moved = 0;       // cascades whose box changed
		std::uint32_t grown = 0;       // of those, the ones that also grew
		std::uint32_t mismatched = 0;  // bit i: cascade i kept its box because its light transform is not the one its fitted box makes
		double shift = 0.0;            // the largest move, in texels
		double growth = 1.0;           // the largest growth of a box's side
	};

	/**
	 * @brief Fits the sun's cascades again to a_drawn, the render frame's camera, which late look and the presentation blend turn and move
	 * away from the one the game side fitted. Render side; reads only its arguments.
	 *
	 * A box that covers the drawn slice to half a texel stays as it is. Otherwise it moves by whole texels, and grows in steps of a
	 * sixteenth only when the drawn slice is wider than it, so a still or slowly turning camera does not shimmer. The sun's axes, the
	 * cameras, splits and ports stay.
	 * @param a_fittedTransforms The light transforms the maps' bookkeeping made for a_fitted's cascades, a_transformCount of them.
	 * @param a_board Written only when the result says refitted.
	 * @param a_transforms Written with the light transform of each cascade a_moved names.
	 */
	SunRefit RefitSun(const Sun::SunFrame& a_fitted, const Snapshot::CameraView& a_drawn, const CascadeTransforms& a_fittedTransforms, std::uint32_t a_transformCount,
		Sun::SunFrame& a_board, CascadeTransforms& a_transforms, std::array<bool, 3>& a_moved);
}
