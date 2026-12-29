// Declarations shared by the Havok world split's files. Internal to src/Simulation.

#pragma once

#include "Simulation/Lane/Physics.h"
#include "Utils/AtomicStats.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Simulation::Physics
{
	namespace detail
	{
		extern bool g_installed;
		extern std::atomic<bool> g_tailStep;
		extern float* g_stepTime;
		extern float* g_stepSize;
		extern float* g_carry;
		extern const std::uint32_t* g_maxSteps;
		extern thread_local bool t_inStep;
		extern std::atomic<DWORD> g_stepThread;

		bool Beside() noexcept;

		struct Stats
		{
			std::atomic<std::uint64_t> steps{ 0 }, stepNs{ 0 }, stepMaxNs{ 0 }, warm{ 0 }, warmNs{ 0 }, psi{ 0 };
			std::atomic<std::uint64_t> cellJobs{ 0 }, cellNs{ 0 }, ragdollJobs{ 0 }, ragdollNs{ 0 };
			std::atomic<std::uint64_t> tailBesideSteps{ 0 };
			std::atomic<std::uint64_t> passes{ 0 }, mainOnly{ 0 };
			// The input set.
			std::atomic<std::uint64_t> queued{ 0 }, replaced{ 0 }, direct{ 0 }, applied{ 0 }, dropped{ 0 }, setMax{ 0 }, applyNs{ 0 };
			std::atomic<std::uint64_t> timeKept{ 0 }, timeRestored{ 0 }, driveTimeDiffers{ 0 }, settersBeside{ 0 };
			std::atomic<std::uint64_t> drainEntries{ 0 };
			// Lane steps' game time against what the steps advanced, in microseconds.
			std::atomic<std::uint64_t> laneUs{ 0 }, advanceUs{ 0 }, capRaised{ 0 };
			std::atomic<std::uint64_t> tailSteps{ 0 }, gateWaits{ 0 }, gateNs{ 0 }, gateMaxNs{ 0 }, gateAtJoin{ 0 }, gateIdle{ 0 };
			std::atomic<std::uint64_t> fronts{ 0 }, frontWaits{ 0 }, frontWaitNs{ 0 }, frontWaitMaxNs{ 0 };
			std::atomic<std::uint64_t> ticks{ 0 }, tickWaits{ 0 }, stepStartWaits{ 0 }, stepStartNs{ 0 }, stepStartMaxNs{ 0 }, tickWaitNs{ 0 }, tickWaitMaxNs{ 0 }, quietMisses{ 0 };
		};
		extern Stats g_stats;

		// After a mark, a segment counts for this long, then stops until the next mark.
		constexpr double kSegmentSeconds = 10.0;
		extern std::atomic<bool> g_counting;
		extern std::string g_segment;
		extern bool g_segmentTimed;
		extern bool g_segmentDumped;
		extern std::chrono::steady_clock::time_point g_segmentStart;
		extern double g_segmentSeconds;
		bool Counting() noexcept;
		inline void Tally(std::atomic<std::uint64_t>& a_counter, std::uint64_t a_add = 1) noexcept
		{
			if (Counting())
				a_counter.fetch_add(a_add, std::memory_order_relaxed);
		}
		/** @brief One wait or step: its count, time and longest time. */
		inline void TallyWait(std::atomic<std::uint64_t>& a_waits, std::atomic<std::uint64_t>& a_ns, std::atomic<std::uint64_t>& a_maxNs, std::uint64_t a_waited) noexcept
		{
			if (!Counting())
				return;
			a_waits.fetch_add(1, std::memory_order_relaxed);
			a_ns.fetch_add(a_waited, std::memory_order_relaxed);
			Util::AtomicMax(a_maxNs, a_waited);
		}

		struct Entry
		{
			RE::bhkRigidBody* body = nullptr;
			float position[4]{};
			float rotation[4]{};
			float stepTime = 0.0f;  // the step time the call would have read
		};
		extern std::mutex g_setLock;
		extern std::vector<Entry> g_set;
		extern std::unordered_map<RE::bhkRigidBody*, std::uint32_t> g_setIndex;

		/** @brief The lane step's time inputs, for its step's start. */
		struct StepTime
		{
			std::atomic<bool> valid{ false };
			float frameDelta = 0.0f, stepSize = 0.0f;
		};
		extern StepTime g_time;
		extern std::atomic<float> g_laneFrameDelta;

		RE::hkpWorld* WorldOf(RE::bhkRigidBody* a_body);
		float StepTimeNow();
		bool Record(RE::bhkRigidBody* a_body, const float* a_position, const float* a_rotation);
		void RestoreStepTime();

		void AcquireStep() noexcept;
		void EndStepHold() noexcept;

		void Dump(std::string_view a_why);

		void AtTickFront();
		void AtTickEnd();
	}
}
