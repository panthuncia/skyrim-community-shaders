#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

namespace DCLF::Diagnostics
{
	/** @brief The scene's private state, for observers to read, and the reports, which read their counters there and reset them. */
	struct SceneView
	{
		static const auto& tracked(const Scene::Coordinator& s) { return s.tracked; }
		static const auto& tables(const Scene::Coordinator& s) { return s.tables; }
		static const auto& mirror(const Scene::Coordinator& s) { return s.mirror; }
		static const auto& stats(const Scene::Coordinator& s) { return s.stats; }
		static std::uint32_t sceneFrame(const Scene::Coordinator& s) { return s.sceneFrame; }
		static const auto& mirrorGeometries(const SceneMirror& m) { return m.geometries; }

		/** @brief Logs the coordinator's lines. Coordinator thread. */
		static void Report(Scene::Coordinator& s, std::uint32_t a_sceneFrame);
		/** @brief The lines of what the render thread keeps, newline-terminated. Render thread. */
		static std::string FrameLines();
		/** @brief The lines of the game half's captures, newline-terminated. */
		static std::string CaptureLines();

	private:
		/** @brief How many slots wait for each reason, and the first of them. */
		static std::string WaitingText(const Scene::Coordinator& s);
		/** @brief What holds the oldest replaced versions, which keep all that was retired after them. */
		static std::string HeldVersionsLine(const Scene::Coordinator& s);
		/** @brief A marked line for each count that should be 0. Resets them. */
		static std::string DefectLines(Scene::Coordinator& s);
	};
}
