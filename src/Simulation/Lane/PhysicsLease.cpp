// The Havok plugin lease. See PhysicsLease.h.

#include "Simulation/Lane/PhysicsLease.h"

#include "Compat/Compat.h"

#include "EnginePorts/MainTick.h"
#include "Simulation/Lane/Physics.h"
#include "Utils/Modules.h"

#include <atomic>

namespace Simulation::PhysicsLease
{
	namespace
	{
		bool g_installed = false;
		std::atomic<bool> g_leaseOn{ false };
		HMODULE g_improvedCamera = nullptr;

		/** @brief Waits while a step runs on another thread. Main thread, at a lease point. */
		void LeaseWait()
		{
			if (g_leaseOn.load(std::memory_order_relaxed))
				Physics::WaitStepEnd();
		}

		/** @brief HUDMenu::PostDisplay (vtable slot 6), wrapping Improved Camera's hook there: its bumper builds the player's shape. */
		struct PostDisplay
		{
			static void thunk(RE::IMenu* a_menu)
			{
				// The tail's step starts whenever the main thread leaves the world alone, so a wait for the running one would not keep the
				// next from starting inside the hook. Without a tail there is nothing to hold off.
				const bool held = Physics::PluginBegin();
				if (!held)
					LeaseWait();
				func(a_menu);
				if (held)
					Physics::PluginEnd();
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Install()
	{
		if (REL::Module::IsVR())
			return;
		// Before the lane's sync point (Physics installs first), so before the lane's Player3D and its UpdateThirdPerson.
		RenderGraph::Engine::MainTick::AddFirst("the Havok plugin lease", LeaseWait);
		g_installed = true;
		logger::info("[PhysicsLease] on");
	}

	void OnDataLoaded()
	{
		if (!g_installed)
			return;
		g_improvedCamera = Compat::IsLoaded(Compat::Mod::ImprovedCamera) ? ::GetModuleHandleW(Compat::Dll(Compat::Mod::ImprovedCamera).data()) : nullptr;
		if (!g_improvedCamera) {
			logger::info("[PhysicsLease] Improved Camera is not loaded; nothing waits");
			return;
		}
		g_leaseOn.store(true);
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_HUDMenu[0] };
		const auto slot = *reinterpret_cast<const std::uintptr_t*>(vtbl.address() + 6 * sizeof(void*));
		if (Util::ModuleAt(slot) == g_improvedCamera) {
			PostDisplay::func = vtbl.write_vfunc(6, PostDisplay::thunk);
			logger::info("[PhysicsLease] Improved Camera loaded; the main tick and its HUDMenu::PostDisplay hook wait while a step runs");
		} else {
			logger::warn("[PhysicsLease] Improved Camera loaded, but HUDMenu::PostDisplay ({:#x}) is not its hook; only the main tick waits", slot);
		}
	}
}
