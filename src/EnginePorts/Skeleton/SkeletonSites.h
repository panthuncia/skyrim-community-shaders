#pragma once

#include <d3d11.h>

namespace RenderGraph::Engine::Skeleton
{
	/** @brief Setup turns the skeleton on only after the call sites are patched. */
	void MarkInstalled();
}

// Render owner, with the engine's context.
namespace RenderGraph::Engine::Skeleton::Sites
{
	/** @brief True when the skeleton takes the clear: a stage or host runs it. False means the caller calls the context now. */
	bool TakeColourClear(ID3D11RenderTargetView* a_view, const FLOAT a_colour[4]);

	bool TakeDepthClear(ID3D11DepthStencilView* a_view, UINT a_flags, FLOAT a_depth, UINT8 a_stencil);

	// Clears that reach the immediate context outside the patched sites. False lets the context record them.
	bool TakeContextColourClear(ID3D11RenderTargetView* a_view, const FLOAT a_colour[4]);

	bool TakeContextDepthClear(ID3D11DepthStencilView* a_view, UINT a_flags, FLOAT a_depth, UINT8 a_stencil);
}
