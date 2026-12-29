#pragma once

#include <d3d11.h>

namespace RenderGraph::Engine::Pipeline
{
	/** @brief Anisotropy at most 8x, for performance. Applied to every sampler the device creates. */
	D3D11_SAMPLER_DESC CapSamplerAnisotropy(const D3D11_SAMPLER_DESC& a_desc);

	/** @brief From the InitD3D hook, after the engine's blend table and before its sampler table. */
	void InstallDeviceHooks(ID3D11Device* a_device);
}
