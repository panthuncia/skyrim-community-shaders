#include "EnginePorts/Tripwire/EngineDevice.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "Globals.h"

#include <atomic>

namespace RenderGraph::Engine::Tripwire
{
	namespace
	{
		/** @brief The installed handles. Never released, since the engine uses them until the process ends. */
		struct Handles
		{
			std::atomic<ID3D11Device*> device{ nullptr };
			std::atomic<ID3D11DeviceContext*> context{ nullptr };
		};

		Handles& Installed()
		{
			static Handles handles;
			return handles;
		}
	}

	void InstallNativeDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context)
	{
		auto& installed = Installed();
		if (!a_device || !a_context || installed.context.load(std::memory_order_acquire))
			return;
		// The reference taken here is never dropped, so an engine Release at shutdown frees nothing still in use.
		KeepEngineObject(a_device);
		KeepEngineObject(a_context);
		installed.device.store(a_device, std::memory_order_release);
		installed.context.store(a_context, std::memory_order_release);
		logger::info("[ORG] tripwire: the engine's device and immediate context are native handles ({} / {})", static_cast<const void*>(a_device), static_cast<const void*>(a_context));
	}

	bool EngineContextInstalled()
	{
		return Installed().context.load(std::memory_order_acquire) != nullptr;
	}

	ID3D11Device* EngineDevice()
	{
		return Installed().device.load(std::memory_order_acquire);
	}

	ID3D11DeviceContext* EngineContext()
	{
		if (auto* context = Installed().context.load(std::memory_order_acquire))
			return context;
		return globals::d3d::context;
	}
}
