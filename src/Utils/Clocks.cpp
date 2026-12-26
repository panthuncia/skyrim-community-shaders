#include "Utils/Clocks.h"

#include <algorithm>

namespace Util
{
	void SleepUntil(std::chrono::steady_clock::time_point a_deadline)
	{
		using clock = std::chrono::steady_clock;
		// The timer may wake late by about a millisecond, more under Wine, so the last one is spun.
		constexpr auto kSpin = std::chrono::milliseconds(1);
		if (const auto left = a_deadline - clock::now(); left > kSpin) {
			// One per thread: a timer holds one due time.
			thread_local const HANDLE timer = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
			LARGE_INTEGER due{};  // relative, in 100 ns units
			due.QuadPart = -(std::max<LONGLONG>)(1, std::chrono::duration_cast<std::chrono::nanoseconds>(left - kSpin).count() / 100);
			if (timer && ::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
				::WaitForSingleObject(timer, INFINITE);
		}
		while (clock::now() < a_deadline)
			YieldProcessor();
	}
}
