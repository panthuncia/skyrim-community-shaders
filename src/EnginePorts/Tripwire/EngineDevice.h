#pragma once

#include <d3d11.h>

/** @brief The engine's device and immediate context: native handles. */
namespace RenderGraph::Engine::Tripwire
{
	/** @brief Once. */
	void InstallNativeDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context);

	/** @brief Null before it is installed. Any thread. */
	ID3D11Device* EngineDevice();

	/**
	 * @brief Before it is installed, globals::d3d::context. The handle keeps what the engine binds, so CS code that reads the engine's
	 * state asks it. Any thread.
	 */
	ID3D11DeviceContext* EngineContext();
}
