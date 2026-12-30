#pragma once

// The water's flow map, which the flow copies write (StartSteps.cpp) and the water draws read.

#include "RenderGraph/FrameAnchors.h"

namespace RenderGraph::Engine::ImageSpace
{
	/** @brief Main thread, at Setup. Makes the map, so the flow copies' pass can name it, and publishes it as kFlowMapId. */
	void SetupFlowMap();

	/** @brief The map the slot holds now. */
	ID3D11Texture2D* FlowMapTexture();

	/** @brief FlowMapTexture, or null for Unified Water's map, which has no UAV and gets no copies. */
	ID3D11Texture2D* FlowCopyTexture();

	/** @brief The texture that kFlowMapId names. */
	const ID3D11Texture2D* PublishedFlowMap();

	FrameAnchors::Texture FlowMapImport();
}
