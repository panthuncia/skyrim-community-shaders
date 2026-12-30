#pragma once

// What Light Limit Fix's local shadow cache reads of the shadow views that DCLF draws. Light Limit Fix includes it without the rest of DCLF's API.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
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
}
