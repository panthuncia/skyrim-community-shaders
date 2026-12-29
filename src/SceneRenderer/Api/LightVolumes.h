#pragma once

// The frame's local shadow lights: cull volumes that BuildDraws tests each object against for its main-pass shadow mask, and the point
// light table that Lighting reads without Light Limit Fix. One contribution only.

#include <cstdint>
#include <string_view>

namespace SceneRenderer::Api
{
	class LightVolumeSink;

	/**
	 * @brief One shadowmap descriptor's cull volume. A light with several has one volume per descriptor, all with the same mask bit.
	 *
	 * - planes: inside where dot(normal, p) - constant >= 0. 0-5 are the frustum and 6-11 the custom planes.
	 * - masks: the active planes in each group of six.
	 */
	struct LightVolume
	{
		std::uint32_t maskBit = 0;
		bool affectsLand = false;
		float sphere[4]{};
		float planes[12][4]{};
		std::uint32_t masks[2]{};
		// A portal-strict point light's light context atlas entry plus 1. Receivers must pass its strict gates. 0 means not gated.
		std::uint32_t portalContext = 0;
	};

	/**
	 * @brief A row of the point light table: what the engine's SetupGeometry (AE 107313) writes to PointLightPosition and PointLightColor.
	 * color is the NiLight's diffuse times its fade and the BSLight's lodDimmer. affectsLand is BSLight +0x61.
	 */
	struct PointLight
	{
		float position[3]{};
		float radius = 0.0f;
		float color[3]{};
		std::uint32_t shadowMaskIndex = ~0u;  // ~0u for a plain light
		bool affectsLand = false;
	};

	/**
	 * @brief The light volumes contribution.
	 *
	 * - landscapeFlags: objects with these property flags take only affectsLand volumes.
	 * - sample: render thread, once per colour commit. Volumes go in the order their mask bits combine.
	 * - pointLightsActive: constant for the session.
	 * - pointLights: shadow lights first, in mask bit order, then plain lights. Returns how many were written.
	 */
	struct LightVolumesContribution
	{
		std::string_view name;
		std::uint64_t landscapeFlags = 0;
		void (*sample)(LightVolumeSink& a_sink) = nullptr;
		bool (*pointLightsActive)() = nullptr;
		std::uint32_t (*pointLights)(PointLight* a_out, std::uint32_t a_capacity) = nullptr;
	};
}
