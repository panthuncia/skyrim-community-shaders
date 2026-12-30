#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>

namespace SceneRenderer
{
	/**
	 * @brief The order of the frame values' sampling and upload jobs, which run one at a time, so the rows they keep need no lock. A job is
	 * dispatched once the one before it called End, so no thread waits for a turn. The order is the kicks', except that an upload passes a
	 * sampling job newer than its ticket that still waits: a render never waits for a newer update. A sampling job waits until its copy group
	 * started and its step's scene table is made, in either order. Any thread.
	 */
	class ValuesChain
	{
	public:
		/** @brief Called under the lock: it must only dispatch. */
		using Dispatch = std::function<void()>;

		enum class Condition : std::uint8_t
		{
			Group = 1,
			Table = 2
		};

		void PushSampling(std::uint64_t a_seq, Dispatch a_dispatch) { Push({ true, kBoth, a_seq, std::move(a_dispatch) }); }
		/** @brief a_ticketSample: the sampling job whose rows it sends, which it waits for. */
		void PushUpload(std::uint64_t a_ticketSample, Dispatch a_dispatch) { Push({ false, 0, a_ticketSample, std::move(a_dispatch) }); }

		/** @brief False when no such job waits. */
		[[nodiscard]] bool Meet(std::uint64_t a_seq, Condition a_condition)
		{
			const std::scoped_lock guard(lock);
			const auto job = std::ranges::find_if(queue, [a_seq](const Job& a_job) { return a_job.sampling && a_job.seq == a_seq; });
			if (job == queue.end())
				return false;
			job->missing &= ~static_cast<std::uint8_t>(a_condition);
			Pump();
			return true;
		}

		/** @brief The last thing the running job does. */
		void End()
		{
			const std::scoped_lock guard(lock);
			running = false;
			Pump();
		}

	private:
		static constexpr std::uint8_t kBoth = 3;
		struct Job
		{
			bool sampling;
			std::uint8_t missing;  // the conditions that don't hold yet
			std::uint64_t seq;     // a sampling job's own, or its ticket's for an upload
			Dispatch dispatch;
		};

		void Push(Job a_job)
		{
			const std::scoped_lock guard(lock);
			queue.push_back(std::move(a_job));
			Pump();
		}

		/** @brief The lock held. */
		void Pump()
		{
			std::optional<std::uint64_t> waiting;  // the oldest sampling job that waits: later ones wait behind it
			bool uploadHeld = false;               // an upload waits for it, so later uploads do too
			for (auto it = queue.begin(); it != queue.end();) {
				const bool run = it->sampling ? (!it->missing && !waiting) : (!uploadHeld && (!waiting || it->seq < *waiting));
				if (!run) {
					if (it->sampling && !waiting)
						waiting = it->seq;
					uploadHeld = uploadHeld || !it->sampling;
					++it;
					continue;
				}
				ready.push_back(std::move(it->dispatch));
				it = queue.erase(it);
			}
			if (running || ready.empty())
				return;
			running = true;
			ready.front()();
			ready.pop_front();
		}

		std::mutex lock;
		std::deque<Job> queue;       // in kick order
		std::deque<Dispatch> ready;  // in the order they will run
		bool running = false;
	};
}
