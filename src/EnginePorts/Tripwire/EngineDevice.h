#pragma once

#include <d3d11.h>

/**
 * @brief The engine's device and immediate context: native handles, which the engine stores in its own globals and in RendererData.
 */
namespace RenderGraph::Engine::Tripwire
{
	/** @brief Records the native handles the engine stored, so ports may install theirs. Once. */
	void InstallNativeDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context);

	/** @brief Whether the engine's device and context pointers hold native handles. Ports gate their installs on it. */
	bool EngineContextInstalled();

	/** @brief The engine's device: its native handle, or null before it is installed. Any thread. */
	ID3D11Device* EngineDevice();

	/**
	 * @brief The engine's immediate context: its native handle once installed, else globals::d3d::context.
	 * The handle keeps what the engine binds, so CS code that reads the engine's state asks it. Any thread.
	 */
	ID3D11DeviceContext* EngineContext();
}
