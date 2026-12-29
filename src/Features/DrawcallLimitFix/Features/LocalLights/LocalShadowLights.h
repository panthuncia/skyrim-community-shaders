#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/LightVolumes.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace RE
{
	class BSShaderProperty;
}
namespace Snapshot
{
	struct FrameSnapshot;
}

namespace DCLF
{
	/**
	 * @brief The scene's shadowless point lights as a game update left them, for the point light table used without Light Limit Fix:
	 * ShadowSceneNode's active lights in order, less the frustum-culled (+0x5C 0xFF) and hidden ones.
	 */
	struct PlainLights
	{
		struct Light
		{
			std::uint64_t key = 0;  // the BSLight's address, never dereferenced
			float position[3]{};
			float radius = 0.0f;
			float color[3]{};
			bool affectsLand = false;
			// The position's presentation clock (Simulation::Publication::Clock).
			std::uint8_t clock = 0;
		};
		// The capture's snapshot id and its sample times by clock (0 unknown), which the render half blends the positions with.
		std::uint64_t id = 0;
		std::array<double, 2> times{};
		std::vector<Light> lights;
	};

	/**
	 * @brief The frame's local spot and point shadow lights, as the main pass's light selection (AE 107784) sees them.
	 * An object takes a light when that light's cull kept it, except landscape objects skip lights whose +0x61 is clear.
	 * Light Limit Fix's ShadowBitMask is the OR of the taken lights' maskIndex bits.
	 */
	struct LocalShadowLights
	{
		struct Light
		{
			std::uint32_t maskBit = 0;  // 1 << maskIndex
			bool affectsLand = false;   // +0x61
			float center[3]{};
			float radius = 0.0f;
			// Per shadowmap descriptor. Inside is dot(normal, p) - constant >= 0.
			struct Volume
			{
				std::array<std::array<float, 4>, 6> planes{};
				std::uint32_t mask = 0;
			};
			std::vector<Volume> volumes;
			// Atlas entry + 1 for a portal-strict point light, whose receivers must pass its strict gates. 0 means not gated.
			std::uint32_t portalContext = 0;
		};
		std::vector<Light> lights;

		static LocalShadowLights Sample();

		/** @brief The update's plain lights. Game thread, after the queued lights and the shadow casters. A null a_snapshot gives no sample times, so nothing blends. */
		static std::shared_ptr<const PlainLights> CapturePlainLights(const ::Snapshot::FrameSnapshot* a_snapshot);

		/** @brief Sets the plain lights SamplePointLights takes. Render thread, at the world render's start. */
		static void AdoptPlainLights(std::shared_ptr<const PlainLights> a_lights);

		/**
		 * @brief The point light table used without Light Limit Fix, in SetupGeometry's order (AE 107313): shadow lights, then the adopted
		 * plain lights, blended to the render's presentation time. When it is full, the plain lights nearest to the eye are kept. Render thread.
		 */
		static std::uint32_t SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity);
	};
}
