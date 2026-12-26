#pragma once

#include <Windows.h>

#include <chrono>
#include <cstdint>

/** @brief The clocks CS times its own work with. Any thread. */
namespace Util
{
	/** @brief steady_clock in nanoseconds. */
	inline std::int64_t ClockNs() noexcept
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	/** @brief QueryPerformanceCounter. */
	inline std::int64_t ClockTicks() noexcept
	{
		LARGE_INTEGER t{};
		::QueryPerformanceCounter(&t);
		return t.QuadPart;
	}

	/** @brief A span of ClockTicks in milliseconds. */
	inline double TicksToMs(std::int64_t a_ticks) noexcept
	{
		static const double msPerTick = [] {
			LARGE_INTEGER frequency{};
			::QueryPerformanceFrequency(&frequency);
			return 1000.0 / static_cast<double>(frequency.QuadPart);
		}();
		return static_cast<double>(a_ticks) * msPerTick;
	}

	/** @brief Sleeps the calling thread until a_deadline, to the precision of a spin. */
	void SleepUntil(std::chrono::steady_clock::time_point a_deadline);

	/** @brief The calling thread's CPU cycles (QueryThreadCycleTime). */
	inline std::int64_t ThreadCycles() noexcept
	{
		ULONG64 cycles = 0;
		::QueryThreadCycleTime(::GetCurrentThread(), &cycles);
		return static_cast<std::int64_t>(cycles);
	}
}
