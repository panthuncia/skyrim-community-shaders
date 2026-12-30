#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Snapshot/ShadowCameras.h"

#include <array>
#include <cstdint>
#include <vector>

namespace RE
{
	class BSShadowLight;
}

namespace SceneRenderer::Api
{
	class ShadowSourceCamera;
}

namespace DCLF
{
	struct LightSelectionFrame;
}

namespace DCLF::Features::Shadows::Local
{
	/** @brief The kept local shadow lights' views: per descriptor, the camera and the planes the light's cull tests. */
	struct LightFrame
	{
		struct Light
		{
			const RE::BSShadowLight* light = nullptr;
			std::vector<ShadowCameras::Camera> views;  // by descriptor
			std::array<float, 4> sphere{};             // the light's position and radius (radius 0: none)
		};
		std::vector<Light> lights;  // this frame's, in the selection's order
		std::uint32_t sceneFrame = ~0u;

		/** @brief a_light's view, or null when it was not selected this frame. */
		const ShadowCameras::Camera* CascadeOf(const RE::BSShadowLight* a_light, std::uint32_t a_descriptor, std::uint32_t a_sceneFrame) const
		{
			if (a_sceneFrame != sceneFrame)
				return nullptr;
			for (const auto& entry : lights)
				if (entry.light == a_light)
					return a_descriptor < entry.views.size() && entry.views[a_descriptor].valid ? &entry.views[a_descriptor] : nullptr;
			return nullptr;
		}

		/** @brief Every view of the frame's lights, with its light's sphere. */
		template <class F>
		void ForEachView(std::uint32_t a_sceneFrame, F&& a_visit) const
		{
			if (sceneFrame != a_sceneFrame)
				return;
			for (const auto& entry : lights)
				for (const auto& view : entry.views)
					if (view.valid)
						a_visit(view, entry.sphere);
		}
	};

	/** @brief Game half. The render side reads its light set's copy. */
	LightFrame& LightsBoard();

	/** @brief Computes the views of a selection's spot and point lights into the board, once their UpdateCamera has run. */
	void RecordLightViews(const LightSelectionFrame& a_selection);

	void LightCamera(Api::ShadowSourceCamera& a_camera);
}
