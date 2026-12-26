// The Havok world split: its state, the input set, the world word that orders the tail's step against the main thread, and the public
// API. See Physics.h. The hooks are in PhysicsHooks.cpp.

#include "Simulation/Lane/Physics.h"
#include "Simulation/Lane/PhysicsInternal.h"

#include "Scheduling/EngineTrace.h"
#include "Utils/AtomicStats.h"
#include "Utils/Runtime.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Simulation::Physics
{
	using namespace detail;

	namespace detail
	{
		bool g_installed = false;
		std::atomic<bool> g_tailStep{ false };  // the split is installed and no unchecked Havok plugin is loaded (kDataLoaded)

		// The Havok step's time globals: bhkWorld::SetFrameDelta's frame delta (the time the next step advances) and step size.
		float* g_frameDelta = nullptr;  // SE 512261 / AE 389089
		float* g_stepSize = nullptr;    // SE 512263 / AE 389091

		thread_local bool t_inStep = false;            // this thread runs the step (its outermost call)

		std::atomic<DWORD> g_stepThread{ 0 };          // the thread running a step, or 0

		// ---- the input set ----

		std::mutex g_setLock;
		std::vector<Entry> g_set;
		std::unordered_map<RE::bhkRigidBody*, std::uint32_t> g_setIndex;

		StepTime g_time;

		RE::hkpWorld* WorldOf(RE::bhkRigidBody* a_body)
		{
			auto* hk = a_body ? static_cast<RE::hkpWorldObject*>(a_body->referencedObject.get()) : nullptr;
			return hk ? hk->world : nullptr;
		}

		bool Record(RE::bhkRigidBody* a_body, const float* a_position, const float* a_rotation)
		{
			if (!WorldOf(a_body))
				return false;
			Entry entry{ .body = a_body };
			std::copy_n(a_position, 3, entry.position);
			std::copy_n(a_rotation, 4, entry.rotation);
			std::scoped_lock lock(g_setLock);
			if (const auto it = g_setIndex.find(a_body); it != g_setIndex.end()) {
				// The last drive wins: a drive sets velocities from the body's current place, which only a step moves.
				auto& kept = g_set[it->second];
				std::copy_n(entry.position, 4, kept.position);
				std::copy_n(entry.rotation, 4, kept.rotation);
				return true;
			}
			a_body->IncRefCount();
			g_setIndex.emplace(a_body, static_cast<std::uint32_t>(g_set.size()));
			g_set.push_back(entry);
			return true;
		}

		/** @brief The step's time inputs from the lane step's set. The stepping thread, before the step; nothing else runs then. */
		void RestoreStepTime()
		{
			if (!g_time.valid.exchange(false, std::memory_order_acq_rel))
				return;
			*g_frameDelta = g_time.frameDelta;
			*g_stepSize = g_time.stepSize;
		}
	}

	namespace
	{
		// ---- the tail's step and the main thread ----
		//
		// One word holds who uses the world: the main thread's player phase (kWorldFront), its main tick (kWorldTick, Player3D and the
		// equip queue) or a short read (kWorldQuiet), a plugin's main-thread world work (kWorldPlugin), a join that waits for the tail
		// (kWorldJoining), and the tail's step proper with its input set (kWorldStep). The Cell animations job holds the step until a player
		// phase has ended after the lane pass released it (by default), or the main thread idles 0.5 ms after its tick or sleeps in the
		// update-rate cap (kWorldIdle), or a join waits: the step then runs beside the middle of a main pass (cull, capture, game frame),
		// where the main thread does not use the world. The step proper itself waits while a player phase, tick, read or plugin's work
		// runs, unless a join waits; a player phase, tick or plugin's work that finds it running waits for its end.
		constexpr std::uint32_t kWorldFront = 1, kWorldQuiet = 2, kWorldStep = 4, kWorldJoining = 8, kWorldTick = 16, kWorldIdle = 32, kWorldPlugin = 64;
		std::atomic<std::uint32_t> g_world{ 0 };
		std::atomic<std::uint64_t> g_frontEnds{ 0 };
		// The main tick's end, counted and timed: a main thread that starts no player phase soon after it (a capped rate waits there,
		// or the next pass is a lane pass, which joins first) lets the step start.
		std::atomic<std::uint64_t> g_tickEnds{ 0 }, g_tickEndNs{ 0 };
		constexpr std::uint64_t kIdleAfterTickNs = 500'000;

		void WakeWorld() noexcept
		{
			::WakeByAddressAll(&g_world);
		}

		/** @brief Waits while the step proper runs. Every clear of a bit wakes the word. */
		void WaitStepProper() noexcept
		{
			auto s = g_world.load(std::memory_order_acquire);
			if (!(s & kWorldStep))
				return;
			const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::HavokWait);
			while (s & kWorldStep) {
				::WaitOnAddress(&g_world, &s, sizeof(s), INFINITE);
				s = g_world.load(std::memory_order_acquire);
			}
		}

		/** @brief Main thread: sets a_bit once the step proper is not running. */
		void AcquireMain(std::uint32_t a_bit) noexcept
		{
			for (auto s = g_world.load(std::memory_order_acquire);;) {
				if (s & kWorldStep) {
					WaitStepProper();
					s = g_world.load(std::memory_order_acquire);
					continue;
				}
				if (g_world.compare_exchange_weak(s, s | a_bit, std::memory_order_acq_rel, std::memory_order_acquire))
					return;
			}
		}
	}

	namespace detail
	{
		/** @brief The tail's stepping thread: the step proper starts once no player phase, tick or read runs, or a join waits. */
		void AcquireStep() noexcept
		{
			for (auto s = g_world.load(std::memory_order_acquire);;) {
				if ((s & (kWorldFront | kWorldTick | kWorldQuiet | kWorldPlugin)) && !(s & kWorldJoining)) {
					// FrontEnd, AtTickEnd, QuietEnd and PluginEnd clear their bits, and JoinBegin sets the join's, each with a wake.
					::WaitOnAddress(&g_world, &s, sizeof(s), INFINITE);
					s = g_world.load(std::memory_order_acquire);
					continue;
				}
				if (g_world.compare_exchange_weak(s, s | kWorldStep, std::memory_order_acq_rel, std::memory_order_acquire))
					return;
			}
		}

		/** @brief The step's hold ends: the main thread's player phase and tick may go on. */
		void EndStepHold() noexcept
		{
			if (g_world.fetch_and(~kWorldStep, std::memory_order_acq_rel) & kWorldStep)
				WakeWorld();
		}

		/** @brief After the frame-job wait, before the lane's sync point (main thread). */
		void AtTickFront()
		{
			// The tick's Player3D reads the player's controller and bodies, and its equip queue adds bodies: not beside the step.
			if (g_tailStep.load(std::memory_order_relaxed))
				AcquireMain(kWorldTick);
		}

		/** @brief After the frame-job wait, after the lane's and CS's callbacks (main thread): the next pass's front begins. */
		void AtTickEnd()
		{
			if (!g_tailStep.load(std::memory_order_relaxed))
				return;
			if (g_world.fetch_and(~kWorldTick, std::memory_order_acq_rel) & kWorldTick)
				WakeWorld();
			g_tickEndNs.store(Util::SteadyNowNs(), std::memory_order_relaxed);
			g_tickEnds.fetch_add(1, std::memory_order_release);
		}
	}

	void WaitStepEnd() noexcept
	{
		if (!g_installed)
			return;
		for (auto stepping = g_stepThread.load(std::memory_order_acquire); stepping != 0 && stepping != ::GetCurrentThreadId();
			 stepping = g_stepThread.load(std::memory_order_acquire)) {
			const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::HavokWait);
			::WaitOnAddress(&g_stepThread, &stepping, sizeof(stepping), INFINITE);
		}
	}

	bool TailStepAllowed() noexcept
	{
		return g_tailStep.load(std::memory_order_relaxed);
	}

	void FrontBegin() noexcept
	{
		if (g_tailStep.load(std::memory_order_relaxed))
			AcquireMain(kWorldFront);
	}

	void FrontEnd() noexcept
	{
		if (!g_tailStep.load(std::memory_order_relaxed))
			return;
		g_frontEnds.fetch_add(1, std::memory_order_acq_rel);
		g_world.fetch_and(~kWorldFront, std::memory_order_acq_rel);
		WakeWorld();
	}

	void JoinBegin() noexcept
	{
		if (!g_installed)
			return;
		g_world.fetch_or(kWorldJoining, std::memory_order_acq_rel);
		WakeWorld();
	}

	void JoinEnd() noexcept
	{
		if (g_installed)
			g_world.fetch_and(~kWorldJoining, std::memory_order_acq_rel);
	}

	void StepWindowOpen() noexcept
	{
		const auto ends = g_frontEnds.load(std::memory_order_acquire);
		const auto ticks = g_tickEnds.load(std::memory_order_acquire);
		for (auto s = g_world.load(std::memory_order_acquire);;) {
			// Idle: the main thread sleeps in the update-rate cap, or a tick ended after the release and no player phase began for a while.
			const bool ticked = g_tickEnds.load(std::memory_order_acquire) != ticks;
			const std::uint64_t sinceTick = ticked ? Util::SteadyNowNs() - g_tickEndNs.load(std::memory_order_relaxed) : 0;
			const bool idle = (s & kWorldIdle) || (ticked && sinceTick > kIdleAfterTickNs);
			const bool due = (s & kWorldJoining) || g_frontEnds.load(std::memory_order_acquire) != ends || idle;
			if (due && !(s & kWorldFront))
				return;
			// A pass with no player phase joins (loads, saves, pauses and moves are special passes, Lane::Join) or idles, and each wakes
			// the word. After a tick's end the wait lasts until kIdleAfterTickNs has passed, rounded up to whole milliseconds.
			DWORD timeout = INFINITE;
			if (ticked && !idle)
				timeout = static_cast<DWORD>((kIdleAfterTickNs - sinceTick + 999'999) / 1'000'000);
			::WaitOnAddress(&g_world, &s, sizeof(s), timeout);
			s = g_world.load(std::memory_order_acquire);
		}
	}

	void StepWindowClose() noexcept
	{
		EndStepHold();
	}

	bool QuietBegin() noexcept
	{
		if (!g_tailStep.load(std::memory_order_relaxed))
			return true;
		for (auto s = g_world.load(std::memory_order_acquire);;) {
			if (s & kWorldStep)
				return false;
			if (g_world.compare_exchange_weak(s, s | kWorldQuiet, std::memory_order_acq_rel, std::memory_order_acquire))
				return true;
		}
	}

	void IdleBegin() noexcept
	{
		if (!g_tailStep.load(std::memory_order_relaxed))
			return;
		g_world.fetch_or(kWorldIdle, std::memory_order_acq_rel);
		WakeWorld();
	}

	void IdleEnd() noexcept
	{
		if (g_tailStep.load(std::memory_order_relaxed))
			g_world.fetch_and(~kWorldIdle, std::memory_order_acq_rel);
	}

	bool PluginBegin() noexcept
	{
		if (!g_tailStep.load(std::memory_order_relaxed))
			return false;
		AcquireMain(kWorldPlugin);
		return true;
	}

	void PluginEnd() noexcept
	{
		if (g_world.fetch_and(~kWorldPlugin, std::memory_order_acq_rel) & kWorldPlugin)
			WakeWorld();
	}

	void QuietEnd() noexcept
	{
		if (!g_tailStep.load(std::memory_order_relaxed))
			return;
		g_world.fetch_and(~kWorldQuiet, std::memory_order_acq_rel);
		WakeWorld();
	}

	namespace
	{
		/**
		 * @brief Gives a lane step its whole time in the Havok step.
		 *
		 * Why it exists: Havok splits each step into at most uMaxNumPhysicsStepsPerUpdate psi steps, each no longer than the step
		 * size. SSE Display Tweaks sets that size (fMaxTime) from the main passes' frame time. A lane step covers several
		 * main passes, so its time is longer than the cap allows: Havok drops the rest into the carry, and the main-only passes'
		 * own SetFrameDelta calls spend it, so physics would run 20-25% slow.
		 * The lane step takes its whole time in the same number of psi steps, as the engine would at the lane's rate, with each
		 * psi step at most 1/30 s.
		 */
		void KeepLaneStepTime() noexcept
		{
			if (!Util::Runtime::In(Util::Runtime::kAll))
				return;
			static auto* const frameDelta = reinterpret_cast<float*>(REL::RelocationID(512261, 389089).address());
			static auto* const stepSize = reinterpret_cast<float*>(REL::RelocationID(512263, 389091).address());
			static auto* const carry = reinterpret_cast<float*>(REL::RelocationID(525047, 411517).address());
			static const auto* const maxSteps = reinterpret_cast<const std::uint32_t*>(REL::RelocationID(512291, 389139).address());
			if (*carry <= 1e-6f || *maxSteps == 0)
				return;
			const float want = *frameDelta + *carry;
			const float size = want / static_cast<float>(*maxSteps);
			if (size > 1.0f / 30.0f)
				return;
			*stepSize = (std::max)(*stepSize, size);
			*frameDelta = want;
			*carry = 0.0f;
		}
	}

	void OnLaneStepTime() noexcept
	{
		KeepLaneStepTime();
		if (!g_installed || !g_frameDelta)
			return;
		g_time.frameDelta = *g_frameDelta;
		g_time.stepSize = *g_stepSize;
		g_time.valid.store(true, std::memory_order_release);
	}
}
