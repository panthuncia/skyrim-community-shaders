// The Havok world split's hooks: the step, the keyframed drive and the input set's apply, and the collision
// damage drain; and the install.

#include "Simulation/Lane/Physics.h"
#include "Simulation/Lane/PhysicsInternal.h"
#include "Snapshot/Holders.h"

#include "Compat/Compat.h"
#include "Compat/Precision.h"

#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/PhysicsLease.h"
#include "Utils/Runtime.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace Simulation::Physics
{
	using namespace detail;

	namespace
	{
		thread_local std::uint32_t t_stepDepth = 0;

		std::mutex g_releaseLock;
		std::vector<RE::bhkRigidBody*> g_release;
		[[maybe_unused]] const bool g_physicsHolders = ::Snapshot::Holders::Register({ .name = "Physics.ReleaseQueue", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Any, .count = [] {
																						  std::scoped_lock lock(g_releaseLock);
																						  return ::Snapshot::Holders::Count{ .items = g_release.size() };
																					  },
			.holds = "a rigid body reference a Havok step's apply took, let go on the main thread when no step runs" });

		void ApplySet();

		// ---- hooks ----

		/** @brief The step, bhkWorld vtable slot 0x32 (SE 76018 / AE 77851): (world, flags), flags 1 for a warm start. */
		struct Step
		{
			static std::uintptr_t thunk(std::uintptr_t a_world, std::uintptr_t a_flags, std::uintptr_t a_c, std::uintptr_t a_d)
			{
				if (t_stepDepth++ != 0) {
					// A nested world, inside the step.
					const auto result = func(a_world, a_flags, a_c, a_d);
					--t_stepDepth;
					return result;
				}
				const bool warm = (a_flags & 1) != 0;
				const bool tailStep = !warm && !::FrameAnchors::IsMainThread() && Lane::TailOutstanding();
				if (tailStep)
					AcquireStep();
				t_inStep = true;
				g_stepThread.store(::GetCurrentThreadId(), std::memory_order_release);
				// The tail's step reads its time through the lane's caves, so the globals stay the main passes' (their player phase reads them
				// while the step runs).
				if (tailStep)
					g_time.valid.store(false, std::memory_order_relaxed);
				else if (!warm)
					RestoreStepTime();
				ApplySet();
				if (tailStep)
					Lane::StepProperBegins();
				const auto result = func(a_world, a_flags, a_c, a_d);
				g_stepThread.store(0, std::memory_order_release);
				::WakeByAddressAll(&g_stepThread);
				t_inStep = false;
				--t_stepDepth;
				if (tailStep) {
					EndStepHold();
					Lane::StepProperEnds();
				}
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief A keyframed body's drive to its node (SE 76268 / AE 78100): (body, position[3], rotation[4]). */
		struct Drive
		{
			static void thunk(RE::bhkRigidBody* a_body, const float* a_position, const float* a_rotation)
			{
				if (!t_inStep && a_body && Record(a_body, a_position, a_rotation))
					return;
				func(a_body, a_position, a_rotation);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		void ApplySet()
		{
			std::vector<Entry> entries;
			{
				std::scoped_lock lock(g_setLock);
				entries.swap(g_set);
				g_setIndex.clear();
			}
			if (entries.empty())
				return;
			// A body that left its world since is not driven.
			for (auto& entry : entries)
				if (WorldOf(entry.body))
					Drive::func(entry.body, entry.position, entry.rotation);
			std::scoped_lock lock(g_releaseLock);
			for (const auto& entry : entries)
				g_release.push_back(entry.body);
		}

		/** @brief Main thread, when no step runs: the set's references dropped (destructors run here, as the Garbage job's do). */
		void ReleaseApplied()
		{
			std::vector<RE::bhkRigidBody*> bodies;
			{
				std::scoped_lock lock(g_releaseLock);
				bodies.swap(g_release);
			}
			for (auto* body : bodies)
				body->DecRefCount();
		}

		/** @brief FOCollisionListener's collision damage drain (SE 25298 / AE 25818), from the end of the TES cell update (SE 13151 / AE 13291). */
		std::atomic<std::uintptr_t> g_drainPending{ 0 };  // the listener whose drain waits for the join

		struct DamageDrain
		{
			static void thunk(std::uintptr_t a_listener)
			{
				// In the tail the drain waits for the join: it applies collision damage, the player's included, which the main iteration reads. The array keeps filling until then; the next step comes after the join.
				if (a_listener && !::FrameAnchors::IsMainThread() && Lane::TailOutstanding()) {
					g_drainPending.store(a_listener, std::memory_order_release);
					return;
				}
				func(a_listener);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void AtJoin()
	{
		if (const auto listener = g_drainPending.exchange(0, std::memory_order_acq_rel))
			DamageDrain::thunk(listener);
	}

	void Install()
	{
		// AE 1.7.104's detoured functions, their globals and the world lock's offset are AE 1.6.1170's.
		if (!Util::Runtime::In(Util::Runtime::kAll))
			return;  // the lane's install stops there
		// Before the lane, so the lease's tick wait runs before the lane's Player3D.
		PhysicsLease::Install();
		g_stepTime = reinterpret_cast<float*>(REL::RelocationID(512261, 389089).address());
		g_stepSize = reinterpret_cast<float*>(REL::RelocationID(512263, 389091).address());
		g_carry = reinterpret_cast<float*>(REL::RelocationID(525047, 411517).address());
		g_maxSteps = reinterpret_cast<const std::uint32_t*>(REL::RelocationID(512291, 389139).address());

		bool ok = true;
		const auto detour = [&]<class T>(T*, REL::RelocationID a_id) {
			stl::detour_thunk<T>(a_id);
			ok = ok && T::func.address() != 0;
		};
		detour(static_cast<Step*>(nullptr), REL::RelocationID(76018, 77851));
		detour(static_cast<Drive*>(nullptr), REL::RelocationID(76268, 78100));
		detour(static_cast<DamageDrain*>(nullptr), REL::RelocationID(25298, 25818));
		if (!ok)
			RenderGraph::Fatal("Havok split", "a Havok hook could not be installed");
		// Before the lane's sync point (Physics installs first): the pass's kind is still this pass's.
		RenderGraph::Engine::MainTick::AddFirst("the Havok split's tick front", AtTickFront);
		RenderGraph::Engine::MainTick::Add("the Havok split's tick end", AtTickEnd);
		// The input set's references drop where no tail runs beside the main thread.
		RenderGraph::Engine::MainTick::AddIdle("the Havok input set's release", [] { ReleaseApplied(); });
		g_installed = true;
		logger::info(
			"[Physics] Havok split: keyframed drives and the lane step's time go through the input set; an overlapped lane step runs "
			"its Havok step in the tail, started after the next player phase");
	}

	void OnDataLoaded()
	{
		if (!g_installed)
			return;
		const auto setting = [](const char* a_name) -> std::string {
			auto* s = RE::GetINISetting(a_name);
			return s ? std::to_string(s->GetInteger()) : std::string("?");
		};
		logger::info("[Physics] iSimType:HAVOK {}, iNumThreads:HAVOK {}, bUseWorldLock:HAVOK {}", setting("iSimType:HAVOK"), setting("iNumThreads:HAVOK"),
			RE::GetINISetting("bUseWorldLock:HAVOK") ? (RE::GetINISetting("bUseWorldLock:HAVOK")->GetBool() ? "1" : "0") : "?");
		PhysicsLease::OnDataLoaded();
		{
			// Plugins that use the Havok world from their own threads or hooks and were not checked against a step beside the main passes.
			std::string loaded;
			for (const auto mod : Compat::UncheckedHavokMods()) {
				if (Compat::IsLoaded(mod))
					loaded += (loaded.empty() ? "" : ", ") + std::string(Compat::Name(mod));
			}
			// Precision runs beside the step only through its compat hooks (Compat/Precision.h).
			if (Compat::IsLoaded(Compat::Mod::Precision) && !Compat::Precision::Install())
				loaded += std::string(loaded.empty() ? "" : ", ") + "Precision (its compat hooks are not in)";
			g_tailStep.store(loaded.empty(), std::memory_order_release);
			if (loaded.empty())
				logger::info("[Physics] no unchecked Havok plugin is loaded: an overlapped lane step runs its Havok step in the tail");
			else
				logger::warn("[Physics] {} use the Havok world and are not checked against a step beside the main passes: every lane step runs inside its pass, which costs frame time", loaded);
		}
	}
}
