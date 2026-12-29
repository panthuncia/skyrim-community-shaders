#pragma once

#include <d3d11.h>

/** @brief The engine's device and immediate context: native handles. */
namespace RenderGraph::Engine::Tripwire
{
	/** @brief Once. */
	void InstallNativeDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context);

	/** @brief Null before it is installed. Any thread. */
	ID3D11Device* EngineDevice();

	/** @brief globals::d3d::context before it is installed. CS code that reads the engine's binds asks this handle. Any thread. */
	ID3D11DeviceContext* EngineContext();
}
