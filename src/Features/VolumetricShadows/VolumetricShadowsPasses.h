#pragma once

#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <functional>
#include <memory>
#include <string_view>

/**
* @brief Volumetric Shadows' shadow map downsample and blur on the render graph.
*
* The engine's shadow maps are drawn inside Main::RenderShadowMaps, so they are final at EarlyPrepass and the passes run there. Two
* downsamples and four blurs write the shared shadow map, which draws read at t18 by its published id. Render thread throughout. Free of ORG/Vulkan includes.
*/
class VolumetricShadowsPasses : public RenderGraph::Port<VolumetricShadowsPasses>
{
public:
	static constexpr std::string_view kName = "Volumetric Shadows";

	/** @brief The shared shadow map's published id. */
	static constexpr std::string_view kShadowCopyId = "VolumetricShadows::ShadowCopy";

	/** @brief At SetupResources. A failure is fatal. */
	void Setup();

	~VolumetricShadowsPasses();

private:
	friend class RenderGraph::Port<VolumetricShadowsPasses>;
	VolumetricShadowsPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
