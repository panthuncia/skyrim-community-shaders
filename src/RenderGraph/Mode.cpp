#include "RenderGraph/Mode.h"

#include "RenderGraph/Backend.h"
#include "RenderGraph/Fatal.h"
#include "Utils/Switches.h"

#include <atomic>

namespace RenderGraph::Mode
{
	namespace
	{
		constexpr int kUnresolved = -1;
		std::atomic<int> g_kind{ kUnresolved };
		std::atomic<bool> g_lockstep{ false };

		Kind FromSwitches()
		{
			const auto backend = Switches::Value("CS_ORG_NATIVE_BACKEND");
			const bool d3d12 = Switches::EqualsNoCase("CS_ORG_NATIVE_BACKEND", "d3d12");
			if (!backend.empty() && !d3d12 && !Switches::EqualsNoCase("CS_ORG_NATIVE_BACKEND", "vulkan"))
				Fatal("graphics mode", fmt::format("CS_ORG_NATIVE_BACKEND={} is not a backend (vulkan or d3d12)", backend));
			if (d3d12 && !Backend::D3D12Built())
				Fatal("graphics mode", "CS_ORG_NATIVE_BACKEND=d3d12, but this build has no D3D12 backend (built with CS_ORG_D3D12=OFF)");
			return d3d12 ? Kind::NativeD3D12 : Kind::NativeVulkan;
		}
	}

	void Resolve()
	{
		const auto kind = FromSwitches();
		int unresolved = kUnresolved;
		const bool lockstep = Switches::On("CS_ORG_NATIVE_LOCKSTEP");
		g_lockstep.store(lockstep, std::memory_order_relaxed);
		if (!g_kind.compare_exchange_strong(unresolved, static_cast<int>(kind), std::memory_order_acq_rel))
			Fatal("graphics mode", "resolved twice");
		logger::info("[ORG] graphics mode: {}{}", Name(kind), lockstep ? ", lockstep (input, update and render in order on the main thread)" : "");
	}

	Kind Current()
	{
		const int kind = g_kind.load(std::memory_order_acquire);
		if (kind == kUnresolved)
			Fatal("graphics mode", "read before the boot resolved it (Mode::Resolve after GraphicsAPI::ApplyAtBoot)");
		return static_cast<Kind>(kind);
	}

	bool Lockstep()
	{
		(void)Current();
		return g_lockstep.load(std::memory_order_relaxed);
	}

	const char* Name(Kind a_kind)
	{
		switch (a_kind) {
		case Kind::NativeVulkan:
			return "native Vulkan";
		case Kind::NativeD3D12:
			return "native D3D12";
		}
		return "unknown";
	}
}
