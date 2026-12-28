#pragma once

// A port of BSShadowDirectionalLight::UpdateCamera (vtable slot 0x10; AE 108496, SE 101499). It sets up the sun's
// shadow cascades for a view camera: the smoothed sun direction, the full-frustum camera and its culling planes, each cascade's
// split distances, camera, texel snapping, clip planes, viewport and accumulator. It writes the same fields the engine's function
// writes, in place. The engine's always returns true, so this returns nothing.
//
// Also here: the render side's refit of those cascades to the camera a render frame is drawn with (RefitSun).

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
	 * @brief The port: the inputs and writes of the engine's UpdateCamera(this, viewCamera), and the hold, which the engine doesn't have.
	 * @param a_light The sun's shadow light.
	 * @param a_viewCamera The camera the cascades cover.
	 * @param a_hold Holds the cascades' extents and moves them by whole texels of the held extent. RefitSun keeps a held box, since it
	 * covers the drawn slice.
	 */
	void UpdateSunCamera(RE::BSShadowDirectionalLight& a_light, const RE::NiCamera& a_viewCamera, bool a_hold);

	/** @brief The engine globals the fit reads that the render side must not: the view's far clamp and the cascades' map size. Game side. */
	void ReadSunFitGlobals(float& a_viewShadowDistance, std::uint32_t& a_resolution);

	/** @brief The sun cascades' light transforms (row-major), by descriptor. */
	using CascadeTransforms = std::array<std::array<float, 16>, 3>;

	/** @brief What RefitSun did. */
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
	 * @brief Fits the sun's cascades again, to a_drawn, the camera the render frame is drawn with. The engine fits each cascade's
	 * box to its slice of the view camera on the game side; late look and the presentation blend then turn and move the drawn
	 * camera away from it. Each cascade keeps the engine's sun axes, camera, splits and port. A box that already covers the drawn
	 * slice to half a texel stays as it is. Otherwise it moves by whole texels, and grows in steps of a sixteenth only when the
	 * drawn slice is wider than the box, so a still or slowly turning camera does not shimmer. The caster planes and the
	 * full-frustum planes are fitted to the drawn camera. Render side; pure: it reads only its arguments.
	 * @param a_fitted The board the game side made, with its Fit.
	 * @param a_drawn The render frame's camera (Snapshot::FrameCamera::View).
	 * @param a_fittedTransforms The light transforms the maps' bookkeeping made for a_fitted's cascades; a_transformCount of them.
	 * @param a_board Written with a_fitted's board, refitted.
	 * @param a_transforms Written with the light transform of each cascade a_moved names.
	 * @param a_moved Which cascades' boxes changed.
	 * @return What it did. Not refitted when a_drawn is the fitted camera or the fit cannot be redone; a_board is not written then.
	 */
	SunRefit RefitSun(const Sun::SunFrame& a_fitted, const Snapshot::CameraView& a_drawn, const CascadeTransforms& a_fittedTransforms, std::uint32_t a_transformCount,
		Sun::SunFrame& a_board, CascadeTransforms& a_transforms, std::array<bool, 3>& a_moved);
}
