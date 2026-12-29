#pragma once

#include <d3d11.h>

/**
 * @brief Names each draw and dispatch the engine's context (a native handle) drops, once per caller chain.
 *
 * With CS_ORG_ENGINE_DRAW_TAP=1, and always for grass and tree LOD groups, a dropped engine draw is an EngineDraw tap error. In development builds
 * so is a game draw outside the engine's draw functions, unless CS_ORG_ENGINE_CENSUS_TAP=0.
 */
namespace RenderGraph::Engine::DrawCensus
{
	/** @brief Must run before any other DispatchCSShader detour. */
	void Install();

	/** @brief Install time: a_take is asked first in every Renderer::SubmitAccumulator. When it returns true the engine's submit does not run. */
	void SetForeignSubmit(bool (*a_take)(const void* a_caller, void* a_camera, void* a_accumulator));
}
