#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief Image Based Lighting's SH projection as compute passes at Prepass.
*
* Projects the environment cubemap and the engine's reflections cubemap into two published SH textures. They are History, since
* the reflection prepass reads last frame's. A missing source clears its SH to zero. The client is declared on the reflection cubemap and the DALC
* mode (Frame/Declare.h), so a change of either switches in with a frame revision. Any failure is fatal.
* Render thread throughout. Free of ORG/Vulkan includes.
*/
class IBLPasses : public RenderGraph::Port<IBLPasses>
{
public:
	static constexpr std::string_view kName = "IBL";

	/** @brief The SH textures' published ids. */
	static constexpr std::string_view kEnvId = "IBL::EnvIBL";
	static constexpr std::string_view kSkyId = "IBL::SkyIBL";

	/** @brief At SetupResources, once a session. A failure is fatal. */
	void Setup();
	~IBLPasses();

private:
	friend class RenderGraph::Port<IBLPasses>;
	IBLPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
