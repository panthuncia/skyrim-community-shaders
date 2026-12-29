#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief Dynamic Cubemaps' update pipeline on the render graph.
*
* The feature's state machine spreads each cubemap over three frames, but every frame records the same: each dispatch is indirect, and
* the commit writes this frame's group counts into the latch, with zero for the rest.
* It runs at DeferredPasses, not DeferredComposite. The composite reads the cubemaps through descriptors the graph does not
* track, so writing them in its epoch would race the read. Render thread throughout.
*/
class DynamicCubemapsPasses : public RenderGraph::Port<DynamicCubemapsPasses>
{
public:
	static constexpr std::string_view kName = "Dynamic Cubemaps";

	// The published ids.
	static constexpr std::string_view kEnvId = "DynamicCubemaps::Env";
	static constexpr std::string_view kEnvReflectionsId = "DynamicCubemaps::EnvReflections";
	static constexpr std::string_view kEnvBC6HId = "DynamicCubemaps::EnvTextureBC6H";
	static constexpr std::string_view kEnvReflectionsBC6HId = "DynamicCubemaps::EnvReflectionsBC6H";

	void Setup();

	/** @brief After the anchor ran. Notes the capture's colour source for the next revision. */
	void AfterUpdate();

	/** @brief The programs reload with every live pipeline, so only the step in flight is dropped. */
	void ClearShaderCache();
	~DynamicCubemapsPasses();

private:
	friend class RenderGraph::Port<DynamicCubemapsPasses>;
	DynamicCubemapsPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
