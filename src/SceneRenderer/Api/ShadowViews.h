#pragma once

// Occlusion maps and shadow sources, all drawn by Core's one shadow engine. Casters are keyed by the engine's render mode, so sources
// own no phase or view bit.

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace SceneRenderer::Api
{
	class OcclusionTargetImport;
	class OccluderLeaf;
	class OcclusionCamera;
	class ShadowLightKept;
	class ShadowSourceCamera;
	class ShadowFocusTargets;

	/** @brief A view of the precipitation accumulator, render mode 0x1C, in Core's slot order. */
	enum class OcclusionMap : std::uint8_t
	{
		Sky,
		Precipitation,
		Count,
	};
	/**
	 * @brief An occlusion map DCLF draws. Core gives each its set phase and view bit.
	 *
	 * - name: of the map's texture when it is imported.
	 * - technique: pure, per walked non-LOD Lighting object. The Utility technique to draw it with, or 0 if it occludes nothing.
	 *   LOD never occludes, because the engine's mask cull does not visit the LOD root.
	 * - minRadius: skip objects with a bound radius of 32 or less, matching Skylighting's size test.
	 * - floorHeight: skip objects wholly below this height, since they cannot block any probe's view of the sky.
	 * - importTarget: for a map in a texture of the feature's, called once. Without it the map is the engine's precipitation mask.
	 */
	struct OcclusionMapContribution
	{
		OcclusionMap map = OcclusionMap::Count;
		std::string_view name;
		std::uint32_t (*technique)(const OccluderLeaf& a_leaf) = nullptr;
		bool minRadius = false;
		float (*floorHeight)() = nullptr;
		void (*importTarget)(OcclusionTargetImport& a_import) = nullptr;
		void (*camera)(OcclusionCamera& a_camera) = nullptr;
	};

	/** @brief Sun and Focus use the clamped render mode, Spot the plain one, Point the paraboloid. */
	enum class ShadowSource : std::uint8_t
	{
		Sun,
		Spot,
		Point,
		Focus,
		Count,
	};
	/**
	 * @brief A shadow source. The feature computes the cameras, with the math in SceneRenderer/Render/Shadow/ShadowCameras.h.
	 *
	 * - camera: render thread, per view. Leaves the camera null when the source has none this frame.
	 * - lightKept: Spot and Point only. Called once per kept light at the end of light selection.
	 * - focusTargets: Focus only, render thread. In the engine's order: target i is the one the shadow mask reads as stencil i + 1.
	 */
	struct ShadowSourceContribution
	{
		ShadowSource source = ShadowSource::Count;
		void (*camera)(ShadowSourceCamera& a_camera) = nullptr;
		void (*lightKept)(const ShadowLightKept& a_light) = nullptr;
		void (*frameStart)(std::uint32_t a_frame) = nullptr;
		void (*focusTargets)(ShadowFocusTargets& a_targets) = nullptr;
	};
}
