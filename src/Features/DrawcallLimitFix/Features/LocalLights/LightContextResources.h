#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace SceneRenderer::Api
{
	class InstallContext;
}
namespace SceneRenderer::Draws
{
	struct SceneBuffers;
}

namespace DCLF::Features::LocalLights
{
	/** @brief The light context atlas and strict gate verdicts. Hold it while you use its descriptors. gatesDescriptor is 0 when no context is strict. */
	struct LightContextPublication
	{
		std::uint32_t frame = 0, descriptor = 0, gatesDescriptor = 0;
		std::uint64_t generation = 0;
		std::vector<std::uint32_t> words, gateWords;
		std::shared_ptr<const void> owner;
	};
	/** @brief Registers the publication at each commit and the cull bindings that read it. */
	void RegisterLightContexts(Api::InstallContext& a_context);
	/** @brief This frame's atlas, never an older frame's. Render thread. */
	std::shared_ptr<const LightContextPublication> CurrentLightContexts(const Draws::SceneBuffers& a_scene, std::uint32_t a_frame);
}
