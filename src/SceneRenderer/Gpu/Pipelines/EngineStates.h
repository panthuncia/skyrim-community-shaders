#pragma once

#include <cstdint>

struct ID3D11BlendState;
struct ID3D11RasterizerState;

namespace SceneRenderer
{
	using RasterStateArray = ID3D11RasterizerState* [2][3][12][2];  // [fill][cull][depth bias][scissor]

	RasterStateArray& EngineRasterStates();
	/** @brief The G-buffer pass's, null until Deferred has made them. */
	ID3D11BlendState* DeferredBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra);
	/**
	 * @brief The engine's own, which the deferred variants replace during the G-buffer pass. Null before the engine made its states. Render
	 * thread, or the main thread before the first world frame.
	 */
	ID3D11BlendState* ForwardBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra);

	/**
	 * @brief The depth-bias mode of the engine's decal groups (AE 106586, AE 106587). Opaque decals use 6 + disableSunShadows while
	 * ToggleDepthBias is set, and blended ones always 10 + disableSunShadows.
	 */
	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup);
	/** @brief For another accumulator, with its +0x51 (disableSunShadows, or a menu's closest point sort). */
	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup, bool a_variant);
}
