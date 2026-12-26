#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief Dynamic Cubemaps' update pipeline on the render graph.
*
* The work of each cubemap is spread over three frames by the feature's state machine, but every frame's recording is the same.
* Each dispatch is indirect, and the commit writes this frame's group counts into the latch, with zero for the rest.
* It runs at DeferredPasses, not DeferredComposite. The ORG composite reads the cubemaps through descriptors the graph does not
* track, so writing them in its epoch would race the read.
* A BC6H copy cannot be a dispatch, since there is no UAV of a block-compressed format.
* The client is declared on the engine's reflection cubemap, so a change of it goes through a frame revision. The textures are made
* once for its size, and another size is fatal. Any failure is fatal. Render thread throughout. Free of ORG/Vulkan
* includes.
*/
class DynamicCubemapsPasses : public RenderGraph::Port<DynamicCubemapsPasses>
{
public:
	static constexpr std::string_view kName = "Dynamic Cubemaps";

	/** @brief The published ids. */
	static constexpr std::string_view kEnvId = "DynamicCubemaps::Env";
	static constexpr std::string_view kEnvReflectionsId = "DynamicCubemaps::EnvReflections";
	static constexpr std::string_view kEnvBC6HId = "DynamicCubemaps::EnvTextureBC6H";
	static constexpr std::string_view kEnvReflectionsBC6HId = "DynamicCubemaps::EnvReflectionsBC6H";

	/** @brief Call at SetupResources, once a session. A failure is fatal. */
	void Setup();

	/** @brief Call after the anchor ran. Notes a new capture colour source for the next revision. */
	void AfterUpdate();

	/** @brief No cubemap counts as encoded until its next publish. The programs reload with every live pipeline. */
	void ClearShaderCache();
	~DynamicCubemapsPasses();

private:
	friend class RenderGraph::Port<DynamicCubemapsPasses>;
	DynamicCubemapsPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
