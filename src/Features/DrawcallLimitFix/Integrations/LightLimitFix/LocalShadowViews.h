#pragma once

// What Light Limit Fix's local shadow cache reads of the shadow views that DCLF draws, and what DCLF's light selection asks of its
// caster rotation. Light Limit Fix includes it without the rest of DCLF's API.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace RE
{
	class BSShadowLight;
}

namespace DCLF::Integrations::LightLimitFix
{
	/** @brief A local spot or point light's first shadow view that DCLF's shadow epoch draws this frame. */
	struct LocalShadowView
	{
		const RE::BSShadowLight* light = nullptr;
		std::uint32_t target = 0;  // RE::RENDER_TARGETS_DEPTHSTENCIL, kSHADOWMAPS for every local light
		std::uint32_t slice = 0;   // the array slice the view draws into
	};

	/**
	 * @brief Render thread, from Main::RenderShadowMaps' return (EarlyPrepass) to the next frame's light selection.
	 * The local lights whose first view this frame's submitted shadow epochs draw, once each, in the engine's order, without focus views.
	 * The slice of a view that was not drawn holds no depth of its light.
	 * a_dropped: the local lights this frame's selection left without a slice. A light in neither list has a view that is only late.
	 */
	void DrawnLocalShadowViews(std::vector<LocalShadowView>& a_out, std::vector<const RE::BSShadowLight*>& a_dropped);

	/**
	 * @brief Render thread, at the render pick: at most a_room of a_candidates (the ones the drawn camera sees) draw shadow maps this
	 * frame. a_required come first (the focus host, which always draws), then the rest in the order of Light Limit Fix's caster rotation.
	 * a_refused: the lights the game half refused, which the rotation leaves out. False without the rotation (local shadows off, or a
	 * cache without slots): the pick keeps the engine's order.
	 */
	bool PickRotatedShadowLights(std::span<const RE::BSShadowLight* const> a_candidates, std::span<const RE::BSShadowLight* const> a_required,
		std::span<const RE::BSShadowLight* const> a_refused, std::uint32_t a_room, std::vector<const RE::BSShadowLight*>& a_out);

	/**
	 * @brief Any thread. The shadow lights that the caster rotation would draw, best first, as the render thread last published them. Null
	 * without the rotation. Lights are keys only.
	 */
	std::shared_ptr<const std::vector<const RE::BSShadowLight*>> ShadowLightRotation();

	/**
	 * @brief Render thread, after EarlyPrepass filled the cache: whether every draw takes a_light's shadow from Light Limit Fix's cached
	 * map and none from the light's channel of the shadow mask.
	 */
	bool LitFromCache(const RE::BSShadowLight* a_light);
}
