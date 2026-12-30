#pragma once

#include <cstdint>

/**
 * @brief Names each draw and dispatch the engine's context (a native handle) drops, once per caller chain.
 *
 * With CS_ORG_ENGINE_DRAW_TAP=1, and always for grass and tree LOD groups, a dropped engine draw is an EngineDraw tap error. In development builds
 * so is a game draw outside the engine's draw functions, unless CS_ORG_ENGINE_CENSUS_TAP=0.
 */
namespace RenderGraph::Engine::DrawCensus
{
	/** @brief Before any other DispatchCSShader detour. */
	void Install();

	/** @brief A call of the engine's context that reaches nothing: its vtable slot and the caller. Only draws and dispatches count. Any thread. */
	void NoteCall(std::uint16_t a_slot, void* a_caller);

	/** @brief Install time. a_take is asked first in every Renderer::SubmitAccumulator. When it returns true the engine's submit does not run. */
	void SetForeignSubmit(bool (*a_take)(const void* a_caller, void* a_camera, void* a_accumulator));
}
