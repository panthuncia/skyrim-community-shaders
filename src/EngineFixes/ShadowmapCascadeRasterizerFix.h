#pragma once

/**
 * @brief The depth bias each of the sun's shadow cascades draws with, against peter-panning and self-shadowing.
 *
 * The engine draws every cascade with one set of rasterizer states. The near cascade needs a larger constant bias than the far
 * ones, whose texels are larger, so each cascade takes its own values in place of the engine's.
 */
struct ShadowmapRasterizerFix
{
	static constexpr uint maxCascades = 3;

	struct ShadowMapRasterizerDescriptor
	{
		int rasterDepthBias;
		float rasterDepthBiasClamp;
		float rasterSlopeScaleBias;
	};

	static constexpr ShadowMapRasterizerDescriptor cascadeDescriptors[maxCascades] = {
		{ 160, 0.015f, 3.2f },
		{ 100, 0.015f, 3.8f },
		{ 100, 0.015f, 3.8f }
	};

	/** @brief Gives a_desc, one of the engine's shadow states, the bias of cascade a_cascade. */
	static void CascadeRasterDesc(D3D11_RASTERIZER_DESC& a_desc, uint a_cascade)
	{
		const auto& bias = cascadeDescriptors[std::min(a_cascade, maxCascades - 1)];
		a_desc.DepthBias = bias.rasterDepthBias;
		a_desc.DepthBiasClamp = bias.rasterDepthBiasClamp;
		a_desc.SlopeScaledDepthBias = bias.rasterSlopeScaleBias;
	}
};
