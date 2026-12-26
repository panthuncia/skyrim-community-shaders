#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief The GBuffer clears of the deferred pass as one render pass, last at the Prepass anchor.
*
* The pass loads each target as a clear. A new clear colour re-records the pass with no build. Render thread. Free of ORG/Vulkan includes.
*/
class ORGDeferredClears : public RenderGraph::Port<ORGDeferredClears>
{
public:
	static constexpr std::string_view kName = "Deferred clears";

	/** @brief At Deferred::SetupResources, once the GBuffer targets exist. A failure is fatal. */
	void Setup();

	~ORGDeferredClears();

private:
	friend class RenderGraph::Port<ORGDeferredClears>;
	ORGDeferredClears();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
