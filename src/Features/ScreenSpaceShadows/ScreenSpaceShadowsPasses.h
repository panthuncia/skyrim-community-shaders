#pragma once

#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <memory>
#include <string_view>

/**
* @brief Screen Space Shadows on the render graph.
*
* At the Prepass anchor, a clear to white then one raymarch pass. Bend's dispatch list changes every frame but the recording
* is kept, so the pass records the list's full capacity. Each dispatch reads constants from the latch and counts from the gate,
* and unused entries stay closed. The output is published, and the colour passes read it at t45.
* Any failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class ScreenSpaceShadowsPasses : public RenderGraph::Port<ScreenSpaceShadowsPasses>
{
public:
	static constexpr std::string_view kName = "Screen Space Shadows";

	/** @brief The shadow texture's published id. */
	static constexpr std::string_view kShadowTextureId = "ScreenSpaceShadows::ShadowTexture";

	/** @brief At SetupResources, once a session. a_desc is the output's description; its size follows the render size. */
	void Setup(const D3D11_TEXTURE2D_DESC& a_desc);

	~ScreenSpaceShadowsPasses();

private:
	friend class RenderGraph::Port<ScreenSpaceShadowsPasses>;
	ScreenSpaceShadowsPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
