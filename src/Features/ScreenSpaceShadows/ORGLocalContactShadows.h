#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief The contact shadows of Light Limit Fix's lights on the render graph, in graph mode.
*
* At the Prepass anchor: a trace at a quarter of the render size, then the blur. Every frame traces its own depth and lights
* (ScreenSpaceShadows::GatherContactLights), so nothing carries over a camera cut. The published result has half the render size, and
* one texel while the setting is off or without Light Limit Fix, which the shaders read as unshadowed.
* Any failure in graph mode is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class ORGLocalContactShadows : public RenderGraph::Port<ORGLocalContactShadows>
{
public:
	static constexpr std::string_view kName = "Local contact shadows";

	/** @brief The result's published id. */
	static constexpr std::string_view kTextureId = "ScreenSpaceShadows::LocalContact";

	/** @brief At Screen Space Shadows' SetupResources, once a session. Outside graph mode it does nothing. */
	void Setup();

	~ORGLocalContactShadows();

private:
	friend class RenderGraph::Port<ORGLocalContactShadows>;
	ORGLocalContactShadows();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
