#pragma once

// MenuViews (graph mode): CS draws the menu scenes in place of the engine's
// renders: UI3DSceneManager::Render's models and the local map. The race menu and world map are the main world render with
// another camera, which DCLF's main view already draws.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>
#include <string>

namespace DCLF::Features::MenuViews
{
	Api::Feature Feature();

	/** @brief The world's membrane passes at the main pass's membrane group (MenuScenesMembranes.cpp, RenderWorldMembranes). Render thread. */
	void DrawWorldMembranes();

	/** @brief The holes and membranes of the world's block-out hosts, right before the forward epoch (RenderWorldBlockOut). Render thread. */
	void DrawWorldBlockOut();
}
