// The Havok world split: its state, the input set, the world word that orders the tail's step against the main thread, and the public API.

#include "Simulation/Lane/Physics.h"
#include "Simulation/Lane/PhysicsInternal.h"

#include "Scheduling/EngineTrace.h"
#include "Simulation/Lane/Lane.h"
#include "Utils/AtomicStats.h"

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
		std::atomic<bool> g_tailStep{ false };

		// The Havok step's time globals: what the next step advances (bhkWorld::SetFrameDelta's delta up to the cap), the psi-step size, the time over the
		// cap and uMaxNumPhysicsStepsPerUpdate:HAVOK's value.
		float* g_stepTime = nullptr;                // SE 512261 / AE 389089
		float* g_stepSize = nullptr;                // SE 512263 / AE 389091
		float* g_carry = nullptr;                   // SE 525047 / AE 411517
		const std::uint32_t* g_maxSteps = nullptr;  // SE 512291 / AE 389139

		thread_local bool t_inStep = false;  // this thread runs the step (its outermost call)

		std::atomic<DWORD> g_stepThread{ 0 };  // the thread running a step, or 0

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
				// The last drive wins, since a drive sets velocities from the body's current place, which only a step moves.
				g_set[it->second] = entry;
				return true;
			}
			a_body->IncRefCount();
			g_setIndex.emplace(a_body, static_cast<std::uint32_t>(g_set.size()));
			g_set.push_back(entry);
			return true;
		}

		/** @brief On the stepping thread, before the step, when nothing else runs. */
		void RestoreStepTime()
		{
			if (!g_time.valid.exchange(false, std::memory_order_acq_rel))
				return;
			*g_stepTime = g_time.frameDelta;
			*g_stepSize = g_time.stepSize;
		}
	}

	namespace
	{
		// Who uses the world: the main thread's player phase (kWorldFront), tick (kWorldTick: Player3D and the equip queue), short read (kWorldQuiet) or
		// plugin work (kWorldPlugin), a waiting join (kWorldJoining) and the tail's step proper (kWorldStep). Those of the main thread and the step proper
		// exclude each other, but a waiting join lets the step go first.
		// The Cell animations job also holds the step until the next player phase has ended, a join waits or the main thread idles (kWorldIdle), so the
		// step runs beside the middle of a main pass (cull, capture), which does not use the world.
		constexpr std::uint32_t kWorldFront = 1, kWorldQuiet = 2, kWorldStep = 4, kWorldJoining = 8, kWorldTick = 16, kWorldIdle = 32, kWorldPlugin = 64;
		std::atomic<std::uint32_t> g_world{ 0 };
		std::atomic<std::uint64_t> g_frontEnds{ 0 };
		// A main thread that starts no player phase soon after its tick (a capped rate, or a lane pass next, which joins first) lets the step start.
		std::atomic<std::uint64_t> g_tickEnds{ 0 }, g_tickEndNs{ 0 };
		// A guess, and too early is safe: a player phase and the step still take turns by the bits above.
		constexpr std::uint64_t kIdleAfterTickNs = 500'000;

		void WakeWorld() noexcept { ::WakeByAddressAll(&g_world); }

		/** @brief Every clear of a bit wakes the word. */
		void WaitWhile(std::uint32_t a_mask) noexcept
		{
			auto s = g_world.load(std::memory_order_acquire);
			if (!(s & a_mask))
				return;
			const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::HavokWait);
			while (s & a_mask) {
				::WaitOnAddress(&g_world, &s, sizeof(s), INFINITE);
				s = g_world.load(std::memory_order_acquire);
			}
		}

		/** @brief Main thread: sets a_bit once the step proper is not running. */
		void AcquireMain(std::uint32_t a_bit) noexcept
		{
			for (auto s = g_world.load(std::memory_order_acquire);;) {
				if (s & kWorldStep) {
					WaitWhile(kWorldStep);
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
		/** @brief The tail's stepping thread: waits until the step proper may start. */
		void AcquireStep() noexcept
		{
			for (auto s = g_world.load(std::memory_order_acquire);;) {
				if ((s & (kWorldFront | kWorldTick | kWorldQuiet | kWorldPlugin)) && !(s & kWorldJoining)) {
					// Whoever clears one of these bits or sets the join's wakes the word.
					::WaitOnAddress(&g_world, &s, sizeof(s), INFINITE);
					s = g_world.load(std::memory_order_acquire);
					continue;
				}
				if (g_world.compare_exchange_weak(s, s | kWorldStep, std::memory_order_acq_rel, std::memory_order_acquire))
					break;
			}
		}

		void EndStepHold() noexcept
		{
			if (g_world.fetch_and(~kWorldStep, std::memory_order_acq_rel) & kWorldStep)
				WakeWorld();
		}

		/** @brief Main thread, after the frame-job wait and before the lane's sync point. */
		void AtTickFront()
		{
			// The tick's Player3D reads the player's controller and bodies, and its equip queue adds bodies.
			if (g_tailStep.load(std::memory_order_relaxed))
				AcquireMain(kWorldTick);
		}

		/** @brief Main thread, after the callbacks of the frame-job wait. */
		void AtTickEnd()
		{
			if (g_tailStep.load(std::memory_order_relaxed)) {
				// Before the wake: the waiting tail reads them as soon as it wakes, and nothing wakes it again for them.
				g_tickEndNs.store(Util::SteadyNowNs(), std::memory_order_relaxed);
				g_tickEnds.fetch_add(1, std::memory_order_release);
				if (g_world.fetch_and(~kWorldTick, std::memory_order_acq_rel) & kWorldTick)
					WakeWorld();
			}
		}
	}

	void WaitStepEnd() noexcept
	{
		for (auto stepping = g_stepThread.load(std::memory_order_acquire); stepping != 0 && stepping != ::GetCurrentThreadId();
			stepping = g_stepThread.load(std::memory_order_acquire)) {
			const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::HavokWait);
			::WaitOnAddress(&g_stepThread, &stepping, sizeof(stepping), INFINITE);
		}
	}

	bool TailStepAllowed() noexcept { return g_tailStep.load(std::memory_order_relaxed); }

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
		g_world.fetch_or(kWorldJoining, std::memory_order_acq_rel);
		WakeWorld();
	}

	void JoinEnd() noexcept { g_world.fetch_and(~kWorldJoining, std::memory_order_acq_rel); }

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
			// Every way a pass without a player phase goes on wakes the word. After a tick's end the wait lasts until kIdleAfterTickNs has passed.
			DWORD timeout = INFINITE;
			if (ticked && !idle)
				timeout = static_cast<DWORD>((kIdleAfterTickNs - sinceTick + 999'999) / 1'000'000);
			::WaitOnAddress(&g_world, &s, sizeof(s), timeout);
			s = g_world.load(std::memory_order_acquire);
		}
	}

	void StepWindowClose() noexcept { EndStepHold(); }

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
		 * @brief Gives a lane step its whole time in the Havok step. Havok takes at most uMaxNumPhysicsStepsPerUpdate psi steps no longer than the step
		 * size, which SSE Display Tweaks sets from the main passes' frame time. The rest of a lane step's time would go to the carry, which the main-only
		 * passes' SetFrameDelta calls spend, and physics would run 20-25% slow. So its psi steps get longer, up to 1/30 s.
		 */
		void KeepLaneStepTime() noexcept
		{
			if (*g_carry <= 1e-6f || *g_maxSteps == 0)
				return;
			const float want = *g_stepTime + *g_carry;
			const float size = want / static_cast<float>(*g_maxSteps);
			if (size > 1.0f / 30.0f)
				return;
			*g_stepSize = (std::max)(*g_stepSize, size);
			*g_stepTime = want;
			*g_carry = 0.0f;
		}
	}

	void OnLaneStepTime() noexcept
	{
		KeepLaneStepTime();
		g_time.frameDelta = *g_stepTime;
		g_time.stepSize = *g_stepSize;
		g_time.valid.store(true, std::memory_order_release);
	}
}
