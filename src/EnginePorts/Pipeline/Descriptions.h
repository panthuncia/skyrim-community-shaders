#pragma once

#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <rhi.h>

/**
* @brief Descriptions of the engine's blend, depth-stencil and rasterizer states, made from GetDesc at each lookup.
*
* Every Find takes a tripwire handle or a D3D11 object and returns null for null. Any thread.
*/
namespace RenderGraph::Engine::Pipeline
{
	struct BlendDescription
	{
		D3D11_BLEND_DESC d3d{};
		rhi::BlendState rhi{};
		bool readsBlendFactor = false;  ///< the engine's factor is always 1
		bool dualSource = false;
		std::string error;
	};

	struct DepthStencilDescription
	{
		D3D11_DEPTH_STENCIL_DESC d3d{};
		rhi::DepthStencilState rhi{};
	};

	struct RasterDescription
	{
		D3D11_RASTERIZER_DESC d3d{};
		rhi::RasterState rhi{};
		bool scissorEnable = false;  ///< no rhi field. False means the pass sets a scissor covering the target.
	};

	/** @name Lookups. a_object may be a tripwire handle or a D3D11 object.
	* @{ */
	std::shared_ptr<const BlendDescription> FindBlend(ID3D11BlendState* a_object);
	std::shared_ptr<const DepthStencilDescription> FindDepthStencil(ID3D11DepthStencilState* a_object);
	std::shared_ptr<const RasterDescription> FindRaster(ID3D11RasterizerState* a_object);
	/** @} */

	/** @name The engine's state tables. Read live, since Deferred swaps entries at runtime. Null when out of range.
	* @{ */
	ID3D11DepthStencilState* EngineDepthStencilState(std::uint32_t a_depthMode, std::uint32_t a_stencilMode);
	ID3D11RasterizerState* EngineRasterState(std::uint32_t a_fill, std::uint32_t a_cull, std::uint32_t a_depthBias, std::uint32_t a_scissor);
	ID3D11BlendState* EngineBlendState(std::uint32_t a_mode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra);
	ID3D11SamplerState* EngineSamplerState(std::uint32_t a_addressMode, std::uint32_t a_filterMode);
	/** @} */
}
