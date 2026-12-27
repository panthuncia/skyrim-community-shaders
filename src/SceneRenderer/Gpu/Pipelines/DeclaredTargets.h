#pragma once

// The formats DCLF's pipelines are built for, read once at setup from the engine target set's declarations. They never
// change in a session, so nothing watches the bound targets each frame.

#include <dxgiformat.h>

#include <cstdint>
#include <span>

namespace SceneRenderer
{
	struct TargetFormats;

	namespace DeclaredTargets
	{
		/** @brief The render targets the main pass binds, in their order. */
		std::span<const std::uint32_t> MainPassTargets();

		/** @brief The main pass's formats: the eight targets the deferred pass draws into, and kMAIN's depth view. */
		TargetFormats MainPass();

		/** @brief The TAA mask's format, the forward pass's second target. */
		DXGI_FORMAT TaaMask();

		/** @brief The shadow maps' depth format: 16-bit, or 32-bit float with bUse16BitsDepthTarget off. */
		DXGI_FORMAT ShadowMap();

		/** @brief The occlusion maps' depth format, the precipitation map's: always 16-bit, whatever the shadow maps are. */
		DXGI_FORMAT OcclusionMap();

		/**
		* @brief Render thread, at CS's setup, after the engine target set is declared and Deferred made its targets. Hands the main pass's
		* formats to DrawPipelines once, before DCLF draws. Fatal when a format is missing.
		*/
		void Init();

		/** @brief Once the game's data has loaded, when the engine's Utility shader exists: the shadow pipelines' inputs. Fatal without it. */
		void InitShadows();
	}
}
