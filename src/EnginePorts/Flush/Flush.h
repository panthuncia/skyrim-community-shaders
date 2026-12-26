#pragma once

#include <d3d11.h>

/**
 * @brief The engine draw census.
 *
 * In graph mode the engine's context (guest or native handle) keeps every bind and drops every draw and dispatch. The census
 * names each dropped engine draw once per caller chain; with CS_ORG_ENGINE_DRAW_TAP=1, and always for grass and tree LOD groups, it is an EngineDraw tap error. In
 * development builds a game draw outside the engine's draw functions is a tap error; CS_ORG_ENGINE_CENSUS_TAP=0 turns that off.
 * CS code that reads what the engine bound asks the engine's context (Tripwire::EngineContext), not D3D11's.
 */
namespace RenderGraph::Engine::Flush
{
	/** @brief Whether the engine's draws are dropped now: graph mode, with the engine's context handle in place. */
	bool EngineDrawsDropped();

	/** @brief Installs the DispatchCSShader detour and the context observer. Must run before any other DispatchCSShader detour. */
	void Install();

	/**
	 * @brief Install time: a_take is asked first in every Renderer::SubmitAccumulator, on the calling thread. When it returns true the scene
	 * is drawn another way, and the engine's submit does not run.
	 */
	void SetForeignSubmit(bool (*a_take)(const void* a_caller, void* a_camera, void* a_accumulator));
}
