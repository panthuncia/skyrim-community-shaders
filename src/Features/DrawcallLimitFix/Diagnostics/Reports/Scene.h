#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>

namespace SceneRenderer
{
	namespace Scene
	{
		class Coordinator;
	}
}

namespace DCLF::Reports
{

	/** @brief The coordinator's own lines when a_sceneFrame crossed into a new window. Coordinator, at a pass's end. */
	void ScenePassEnd(Scene::Coordinator& a_store, std::uint32_t a_sceneFrame);
	/** @brief The lines of what the render thread keeps, newline-terminated. Render thread. */
	std::string SceneFrameLines();
	/** @brief The frame's report lines. Render thread, Present, while DCLF runs. */
	void RenderThread(std::uint32_t a_frame);
	/** @brief The game half's capture lines and the GateReleases report point's, when a_frame crossed into a new window. Game half, frame start. */
	void GateReleases(std::uint32_t a_frame);
}
