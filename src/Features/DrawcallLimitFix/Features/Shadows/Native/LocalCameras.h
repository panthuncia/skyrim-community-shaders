#pragma once

// Ports of the per-light work CalculateActiveShadowCasterLights (AE 107137, SE 100419) does for each shadow light, so
// CS can select the shadow lights itself. Each function is a drop-in for the engine function it names: same inputs, and the
// same writes to the light, its cameras, accumulators, culling process and the engine's globals. Inside the light selection: the
// game half for the world, a menu scene's render for its lights. The float math keeps the engine's operation order.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>

namespace RE
{
	class BSShadowLight;
	class BSShadowFrustumLight;
	class BSShadowParabolicLight;
	class NiCamera;
}

namespace DCLF::Features::Shadows::Native
{
	/**
	 * @brief BSShadowFrustumLight::UpdateCamera (vtable slot 0x10; AE 108618, SE 101615). Moves a dynamic light's camera to
	 * the light, makes the accumulator on first use, and tests the light's frustum against the view camera's. Writes frustrumCull
	 * (+0x5C) and lodDimmer. Returns whether the light is visible. With a_inView the view test culls nothing: it is written there,
	 * and the light is visible unless its own tests (hidden, no camera, LOD fade) fail.
	 */
	bool UpdateFrustumCamera(RE::BSShadowFrustumLight& a_light, const RE::NiCamera& a_viewCamera, bool* a_inView = nullptr);

	/**
	 * @brief BSShadowParabolicLight::UpdateCamera (vtable slot 0x10; AE 108625, SE 101622). Moves a dynamic light's two
	 * hemisphere cameras to the light and tests its sphere against the view camera's planes. Returns whether the light is visible.
	 * a_inView as UpdateFrustumCamera's.
	 */
	bool UpdateParabolicCamera(RE::BSShadowParabolicLight& a_light, const RE::NiCamera& a_viewCamera, bool* a_inView = nullptr);

	/**
	 * @brief The focus host's focus cameras (AE 107601, SE 100817). One
	 * orthographic camera per focus target, looking along the light's first camera, sized to the target's bound, with a port that
	 * shrinks with the target's distance from a_worldCamera. Makes the cameras on first use.
	 */
	void UpdateFocusCameras(RE::BSShadowLight& a_light, const RE::NiCamera& a_worldCamera);

	/**
	 * @brief The scissor rectangle CalculateActive computes for a kept light. Projects the light's sphere with the world camera into
	 * projectedBoundingBox (+0x544..+0x550, in screen pixels). With the camera inside the sphere the rectangle is the whole screen, and
	 * the bit a_shadowLightCount (gLastFrameEnabledShadowCasterLightsCount2 before the light's Accumulate) is set in the engine's
	 * camera-inside mask.
	 */
	void ProjectLightRect(RE::BSShadowLight& a_light, const RE::NiCamera& a_worldCamera, std::uint32_t a_shadowLightCount);

	/**
	 * @brief Vtable slot 0x0C, ReturnShadowmaps (BSShadowLight AE 107600 / SE 100816, BSShadowParabolicLight AE 108628
	 * / SE 101625, BSShadowDirectionalLight AE 108491 / SE 101497). Gives the light's shadow map slices back.
	 */
	void ReturnShadowmaps(RE::BSShadowLight& a_light);

	/**
	 * @brief CalculateActive's branch for a light it does not keep: clears the light's portal entry visibility, then returns its
	 * shadow maps.
	 */
	void ReleaseLight(RE::BSShadowLight& a_light);

	/**
	 * @brief The bookkeeping of Accumulate (vtable slot 9; BSShadowFrustumLight AE 108615 / SE 101612,
	 * BSShadowParabolicLight AE 108626 / SE 101623, BSShadowDirectionalLight AE 108488), without its cull and pass registration. Sets the first accumulator's
	 * light index (+0x160) and mask bit (+0x164), gives a two-sided paraboloid's culling process its back accumulator, and advances
	 * a_globalCount by the light's views. Other classes do nothing.
	 */
	void AccumulateBookkeeping(RE::BSShadowLight& a_light, std::uint32_t& a_globalCount);

	/**
	 * @brief The focus accumulation (AE 107603, SE 100819) without its registration: each focus descriptor enabled, its
	 * accumulator made on first use (render mode 0xE, no decals) and pointed at the main shadow scene node. DCLF draws the focus views
	 * from its own tables, so nothing is registered.
	 */
	void PrepareFocusAccumulators(RE::BSShadowLight& a_light);
}
