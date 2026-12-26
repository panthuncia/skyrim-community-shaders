// The Havok world split's hooks: the step, its psi steps, the timed frame jobs, the keyframed drive and the input set's apply,
// the body setters and the collision damage drain; and the install.

#include "Simulation/Lane/Physics.h"
#include "Simulation/Lane/PhysicsInternal.h"
#include "Snapshot/Holders.h"

#include "Compat/Compat.h"
#include "Compat/Precision.h"

#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/PhysicsCost.h"
#include "Testing/Testing.h"
#include "Utils/AtomicStats.h"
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
		float* g_carry = nullptr;                   // the time over the cap, carried: SE 525047 / AE 411517
		const std::uint32_t* g_maxSteps = nullptr;  // uMaxNumPhysicsStepsPerUpdate:HAVOK's value: SE 512291 / AE 389139

		thread_local std::uint32_t t_stepDepth = 0;
		thread_local std::uint32_t t_driveDepth = 0;  // inside a keyframed drive (SE 76268 / AE 78100)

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
				const bool tail = Lane::TailOutstanding();
				const float advance = tailStep ? g_laneFrameDelta.load(std::memory_order_relaxed) : *g_frameDelta;
				const auto start = Util::SteadyNowNs();
				const auto result = func(a_world, a_flags, a_c, a_d);
				const auto ns = Util::SteadyNowNs() - start;
				g_stepThread.store(0, std::memory_order_release);
				::WakeByAddressAll(&g_stepThread);
				t_inStep = false;
				--t_stepDepth;
				if (tailStep) {
					EndStepHold();
					Lane::StepProperEnds();
					if (Counting())
						g_stats.tailSteps.fetch_add(1, std::memory_order_relaxed);
				}
				if (Counting()) {
					auto& s = g_stats;
					if (warm) {
						s.warm.fetch_add(1, std::memory_order_relaxed);
						s.warmNs.fetch_add(ns, std::memory_order_relaxed);
					} else {
						s.advanceUs.fetch_add(static_cast<std::uint64_t>(advance * 1e6f), std::memory_order_relaxed);
						s.steps.fetch_add(1, std::memory_order_relaxed);
						s.stepNs.fetch_add(ns, std::memory_order_relaxed);
						Util::AtomicMax(s.stepMaxNs, ns);
						if (tail)
							s.tailBesideSteps.fetch_add(1, std::memory_order_relaxed);
					}
				}
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief hkpWorld::stepDeltaTime (SE 60562 / AE 61410): one psi step of the single-threaded path. */
		struct PsiStep
		{
			static std::uint32_t thunk(void* a_world, float a_seconds)
			{
				if (t_inStep && Counting())
					g_stats.psi.fetch_add(1, std::memory_order_relaxed);
				return func(a_world, a_seconds);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief A frame job: the Cell animations job (SE 38111 / AE 39067) or Ragdoll post physics (SE 38112 / AE 39068). */
		template <bool Ragdoll>
		struct TimedJob
		{
			static void thunk(void* a_data)
			{
				const auto start = Util::SteadyNowNs();
				func(a_data);
				if (!Counting())
					return;
				const auto ns = Util::SteadyNowNs() - start;
				(Ragdoll ? g_stats.ragdollJobs : g_stats.cellJobs).fetch_add(1, std::memory_order_relaxed);
				(Ragdoll ? g_stats.ragdollNs : g_stats.cellNs).fetch_add(ns, std::memory_order_relaxed);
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
				++t_driveDepth;
				func(a_body, a_position, a_rotation);
				--t_driveDepth;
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
			const auto start = Util::SteadyNowNs();
			const float now = StepTimeNow();
			std::uint64_t applied = 0, dropped = 0, differs = 0;
			for (auto& entry : entries) {
				if (!WorldOf(entry.body)) {
					++dropped;
					continue;
				}
				if (entry.stepTime != now)
					++differs;
				++t_driveDepth;
				Drive::func(entry.body, entry.position, entry.rotation);
				--t_driveDepth;
				++applied;
			}
			{
				std::scoped_lock lock(g_releaseLock);
				for (const auto& entry : entries)
					g_release.push_back(entry.body);
			}
			if (!Counting())
				return;
			auto& s = g_stats;
			s.applied.fetch_add(applied, std::memory_order_relaxed);
			s.dropped.fetch_add(dropped, std::memory_order_relaxed);
			s.driveTimeDiffers.fetch_add(differs, std::memory_order_relaxed);
			s.applyNs.fetch_add(Util::SteadyNowNs() - start, std::memory_order_relaxed);
			Util::AtomicMax(s.setMax, entries.size());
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

		/** @brief A body setter outside a drive: bhkRigidBody::SetLinearVelocity (SE 76259 / AE 78089) or SetAngularVelocity (SE 76260 / AE 78090). */
		template <int N>
		struct Setter
		{
			static void thunk(RE::bhkRigidBody* a_body, const void* a_value)
			{
				if (!t_driveDepth && Counting() && Beside())
					g_stats.settersBeside.fetch_add(1, std::memory_order_relaxed);
				func(a_body, a_value);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief bhkRigidBody's SetPositionAndRotation (vtable slot 0x37) on bhkRigidBody (N 0) and bhkRigidBodyT (N 1). */
		template <int N>
		struct SetPositionAndRotation
		{
			static void thunk(RE::bhkRigidBody* a_body, void* a_position, void* a_rotation)
			{
				if (!t_driveDepth && Counting() && Beside())
					g_stats.settersBeside.fetch_add(1, std::memory_order_relaxed);
				func(a_body, a_position, a_rotation);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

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
				if (Counting() && a_listener)
					g_stats.drainEntries.fetch_add(*reinterpret_cast<const std::uint32_t*>(a_listener + 0x20), std::memory_order_relaxed);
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
		PhysicsCost::Install();
		g_frameDelta = reinterpret_cast<float*>(REL::RelocationID(512261, 389089).address());
		g_stepSize = reinterpret_cast<float*>(REL::RelocationID(512263, 389091).address());
		g_carry = reinterpret_cast<float*>(REL::RelocationID(525047, 411517).address());
		g_maxSteps = reinterpret_cast<const std::uint32_t*>(REL::RelocationID(512291, 389139).address());

		bool ok = true;
		const auto detour = [&]<class T>(T*, REL::RelocationID a_id) {
			stl::detour_thunk<T>(a_id);
			ok = ok && T::func.address() != 0;
		};
		detour(static_cast<Step*>(nullptr), REL::RelocationID(76018, 77851));
		detour(static_cast<PsiStep*>(nullptr), REL::RelocationID(60562, 61410));
		detour(static_cast<TimedJob<false>*>(nullptr), REL::RelocationID(38111, 39067));
		detour(static_cast<TimedJob<true>*>(nullptr), REL::RelocationID(38112, 39068));
		detour(static_cast<Drive*>(nullptr), REL::RelocationID(76268, 78100));
		detour(static_cast<Setter<0>*>(nullptr), REL::RelocationID(76259, 78089));
		detour(static_cast<Setter<1>*>(nullptr), REL::RelocationID(76260, 78090));
		detour(static_cast<DamageDrain*>(nullptr), REL::RelocationID(25298, 25818));
		{
			REL::Relocation<std::uintptr_t> body{ RE::VTABLE_bhkRigidBody[0] };
			SetPositionAndRotation<0>::func = body.write_vfunc(0x37, SetPositionAndRotation<0>::thunk);
			REL::Relocation<std::uintptr_t> bodyT{ RE::VTABLE_bhkRigidBodyT[0] };
			SetPositionAndRotation<1>::func = bodyT.write_vfunc(0x37, SetPositionAndRotation<1>::thunk);
		}
		if (!ok)
			RenderGraph::Fatal("Havok split", "a Havok hook could not be installed");
		// Before the lane's sync point (Physics installs first): the pass's kind is still this pass's.
		RenderGraph::Engine::MainTick::AddFirst("the Havok split's tick front", AtTickFront);
		RenderGraph::Engine::MainTick::Add("the Havok split's tick end", AtTickEnd);
		// The input set's references drop where no tail runs beside the main thread.
		RenderGraph::Engine::MainTick::AddIdle("the Havok input set's release", [] { ReleaseApplied(); });
		::Testing::RegisterExitReport([] {
			if (!g_segmentDumped || Counting())
				Dump("at exit");
		});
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
		PhysicsCost::OnDataLoaded();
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
				logger::warn("[Physics] {} use the Havok world and are not checked against a step beside the main passes: every lane step runs inside its pass, which costs frame time and is not tested", loaded);
		}
	}
}
