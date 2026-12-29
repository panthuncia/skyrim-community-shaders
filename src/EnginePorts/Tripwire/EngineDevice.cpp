#include "EnginePorts/Tripwire/EngineDevice.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "Globals.h"

#include <atomic>

namespace RenderGraph::Engine::Tripwire
{
	namespace
	{
		// Never released, since the engine uses them until the process ends.
		constinit std::atomic<ID3D11Device*> g_engineDevice{ nullptr };
		constinit std::atomic<ID3D11DeviceContext*> g_engineContext{ nullptr };
	}

	void InstallNativeDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context)
	{
		KeepEngineObject(a_device);
		KeepEngineObject(a_context);
		g_engineDevice.store(a_device, std::memory_order_release);
		g_engineContext.store(a_context, std::memory_order_release);
		logger::info("[ORG] tripwire: the engine's device and immediate context are native handles ({} / {})", static_cast<const void*>(a_device), static_cast<const void*>(a_context));
	}

	ID3D11Device* EngineDevice() { return g_engineDevice.load(std::memory_order_acquire); }

	ID3D11DeviceContext* EngineContext()
	{
		auto* const context = g_engineContext.load(std::memory_order_acquire);
		return context ? context : globals::d3d::context;
	}
}
