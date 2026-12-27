#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace Util
{
	/**
	 * @brief Decides what to log about a call that another library can refuse in every frame: each cause the first time, and the first
	 * call that works after a cause was logged. A call that keeps changing between the two adds no more lines. Thread-safe.
	 */
	class RefusalLog
	{
	public:
		/** @brief The call was refused. True when a_cause is new, so the caller logs it. Keep causes a small set of texts. */
		bool Refused(std::string_view a_cause)
		{
			const std::scoped_lock lock(mutex);
			const bool fresh = causes.emplace(a_cause).second;
			if (fresh)
				reported.store(true, std::memory_order_release);
			if (reported.load(std::memory_order_relaxed))
				++refused;
			return fresh;
		}

		/** @brief The call worked. After a logged cause: how often it was refused since then, for the caller to log. Otherwise 0. */
		std::uint64_t Accepted()
		{
			if (!reported.load(std::memory_order_acquire))
				return 0;
			const std::scoped_lock lock(mutex);
			reported.store(false, std::memory_order_relaxed);
			return std::exchange(refused, 0);
		}

	private:
		std::mutex mutex;
		std::set<std::string, std::less<>> causes;
		std::uint64_t refused = 0;
		std::atomic<bool> reported{ false };  // a cause was logged and no call has worked since
	};
}
