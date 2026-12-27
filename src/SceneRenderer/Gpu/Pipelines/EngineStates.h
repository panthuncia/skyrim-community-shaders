#pragma once

#include <cstdint>

struct ID3D11BlendState;
struct ID3D11RasterizerState;

namespace SceneRenderer
{
	/**
	 * @brief The engine's raster state table, its blend states as Deferred keeps them, and the globals that pick a decal's depth bias.
	 */
	using RasterStateArray = ID3D11RasterizerState* [2][3][12][2];  // [fill][cull][depth bias][scissor]

	RasterStateArray& EngineRasterStates();
	/** @brief The G-buffer pass's blend state at these indices, or null until Deferred has made them. */
	ID3D11BlendState* DeferredBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra);
	/**
	 * @brief The engine's own blend state at these indices, which the deferred variants replace during the G-buffer pass: Deferred's kept
	 * table, or the engine's, which is unchanged until Deferred keeps it. Null before the engine made its states. Render thread, or the
	 * main thread before the first world frame.
	 */
	ID3D11BlendState* ForwardBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra);

	/**
	 * @brief The depth-bias mode the engine's decal groups draw with (FUN_1414b3bb0, FUN_1414b3d50, checked against real draws).
	 * Opaque decals use 6 + disableSunShadows while ToggleDepthBias is set. Blended decals always use 10 + disableSunShadows.
	 */
	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup);
	/** @brief The same for an accumulator other than the world's, with its +0x51 (disableSunShadows there, the closest point sort in a menu). */
	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup, bool a_variant);
}
