#pragma once

// The scene renderer's part of a native frame. The render graph's native frame calls these at their points; the scene renderer
// (Drawcall Limit Fix) sets them at static initialisation, so they are set before any frame runs.

#include <cstdint>
#include <memory>
#include <utility>

namespace Snapshot
{
	struct FrameSnapshot;
}

namespace RenderGraph::Engine::Native
{
	struct SceneClient
	{
		/** @brief The game half starts: before Main::Draw's game half reads the scene. Game thread. */
		void (*gameHalfStart)() = nullptr;
		/** @brief The game half's ticket, which its render half renders. Game thread, after SetupSunAndSky. */
		std::shared_ptr<const void> (*gameTicket)() = nullptr;
		/** @brief The game half ends: the late poses are confirmed with the scene graph as the render half sees it. Game thread. */
		void (*gameHalfEnd)() = nullptr;
		/** @brief Without Light Limit Fix: the update's plain lights, for the point light table. Game thread, after the queued lights and the shadow casters. */
		std::shared_ptr<const void> (*capturePlainLights)(const ::Snapshot::FrameSnapshot& a_snapshot) = nullptr;
		/** @brief The plain lights of the world render that starts, or null. Render thread. */
		void (*adoptPlainLights)(std::shared_ptr<const void> a_lights) = nullptr;
		/** @brief A routed render starts: the frame renders the game half's ticket. Render thread. */
		void (*beginRenderHalf)() = nullptr;
		/** @brief The world's depth draws are done. Render thread. */
		void (*depthPassDrawn)() = nullptr;
		/** @brief A newer snapshot replaced a_old's before a render took it. a_fresh is null when the newer one is not a routed update's. */
		void (*ticketSuperseded)(const std::shared_ptr<const void>& a_old, const std::shared_ptr<const void>& a_fresh) = nullptr;
		/** @brief The adopted snapshot's ticket, which this frame renders. Render thread. */
		void (*expectTicket)(std::shared_ptr<const void> a_ticket) = nullptr;
		/** @brief Whether the scene renderer's epochs are submitted this frame. False during a load hold, which can start inside a frame. Render thread. */
		bool (*epochsRun)() = nullptr;
		/** @brief Whether the scene renderer draws the shadow views. Render thread. */
		bool (*drawsShadowViews)() = nullptr;
		/**
		 * @brief Whether Main::RenderDepth runs. The main depth is cleared elsewhere too, as in a menu's 3D scene, and only RenderDepth's
		 * clear is the Z-prepass's. Render thread.
		 */
		bool (*inDepthPass)() = nullptr;

		/** @brief The first callback nobody set, or null. */
		const char* Missing() const
		{
			const std::pair<const char*, bool> callbacks[]{
				{ "gameHalfStart", gameHalfStart != nullptr },
				{ "gameTicket", gameTicket != nullptr },
				{ "gameHalfEnd", gameHalfEnd != nullptr },
				{ "capturePlainLights", capturePlainLights != nullptr },
				{ "adoptPlainLights", adoptPlainLights != nullptr },
				{ "beginRenderHalf", beginRenderHalf != nullptr },
				{ "depthPassDrawn", depthPassDrawn != nullptr },
				{ "ticketSuperseded", ticketSuperseded != nullptr },
				{ "expectTicket", expectTicket != nullptr },
				{ "epochsRun", epochsRun != nullptr },
				{ "drawsShadowViews", drawsShadowViews != nullptr },
				{ "inDepthPass", inDepthPass != nullptr },
			};
			for (const auto& [name, set] : callbacks)
				if (!set)
					return name;
			return nullptr;
		}
	};

	/** @brief The scene renderer's callbacks. RenderThread::InstallHooks stops the game when one is missing, so callers don't ask. */
	inline SceneClient sceneClient;
}
