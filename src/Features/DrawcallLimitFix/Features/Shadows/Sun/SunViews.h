#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RE/N/NiFrustum.h"
#include "RE/N/NiMatrix3.h"
#include "Snapshot/ShadowCameras.h"

#include <array>
#include <cstdint>

namespace SceneRenderer::Api
{
	class ShadowSourceCamera;
}

namespace DCLF::Features::Shadows::Sun
{
	/** @brief What a fit of the sun's cascades takes besides the camera. The game side reads them once an update (Native::UpdateSunCamera). */
	struct SunInputs
	{
		static constexpr std::uint32_t kMaxCascades = 3;  // the light's split arrays hold 3

		/** @brief An engine camera's limits on its near plane. */
		struct NearLimits
		{
			float minNear = 0.0f;
			float maxFarNearRatio = 0.0f;
		};

		std::uint32_t count = 0;                         // cascades
		RE::NiMatrix3 basis{};                           // the shadow cameras' rotation: columns along the sun, up and right
		float viewShadowDistance = 0.0f;                 // clamps the view's far distance
		float overlap = 0.0f;                            // half the range in which two cascades blend
		std::array<float, kMaxCascades> start{}, end{};  // the split distances
		std::uint32_t resolution = 0;                    // the cascades' shadow map size
		bool fullViewPort = false;                       // bDirShadowMapFullViewPort:Display
		bool hold = false;                               // the cascades keep their extents
		NearLimits fullNear;
		std::array<NearLimits, kMaxCascades> cascadeNear{};
	};

	/** @brief The sun's views as one camera sees them (Native::FitSun): each cascade's camera and the planes of the full-frustum cull. */
	struct SunFrame
	{
		static constexpr std::uint32_t kMaxCascades = SunInputs::kMaxCascades;

		/** @brief A cascade as the engine's descriptor and camera keep it. */
		struct Box
		{
			RE::NiFrustum frustum{};
			std::array<std::int32_t, 4> port{};  // left, right, top, bottom
			float unitsPerTexel = 1.0f;
		};

		std::uint32_t sceneFrame = ~0u;
		std::uint32_t count = 0;
		std::array<ShadowCameras::Camera, kMaxCascades> cascades{};
		std::array<std::array<float, 16>, kMaxCascades> transforms{};  // the light transforms, row-major
		ShadowCameras::Planes fullFrustum;                             // what the full-frustum cull tests (Process2)
		std::array<Box, kMaxCascades> boxes{};
		SunInputs inputs;
		bool valid = false;

		const ShadowCameras::Camera* CascadeOf(std::uint32_t a_descriptor, std::uint32_t a_sceneFrame) const
		{
			if (!valid || sceneFrame != a_sceneFrame || a_descriptor >= count || !cascades[a_descriptor].valid)
				return nullptr;
			return &cascades[a_descriptor];
		}
	};

	/** @brief Game half. The render side reads its light set's copy. */
	SunFrame& SunBoard();

	void SunCamera(Api::ShadowSourceCamera& a_camera);
}
