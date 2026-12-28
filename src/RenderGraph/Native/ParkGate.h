#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace RenderGraph::Engine::Native
{
	/**
	 * @brief How the render thread is made to stand between two frames, so that another thread may render. It knows no engine type.
	 *
	 * Any thread may Park. The main thread starts the render thread and lets it go on. The render thread calls StandIfAsked between
	 * frames.
	 * - `asked`: a parker wants the thread to stand, or it stands for one. Only StartOrResume clears it, so it does not say whether the
	 *   last frame has ended.
	 * - `parked`: the last frame has ended. Only the render thread changes it.
	 *
	 * Every parker, the first or a later one, waits for `parked`. That wait ends: the render thread needs nothing of a parker to end its
	 * frame, and it looks at `asked` after every frame. StartOrResume can clear `asked` in between, so a parker that still
	 * waits asks again.
	 */
	class ParkGate
	{
	public:
		/** @brief Main, after a routed publish: true when the caller must create the render thread, once. Else a standing thread goes on. */
		bool StartOrResume()
		{
			{
				const std::scoped_lock lock(mutex);
				if (!std::exchange(started, true)) {
					running.store(true, std::memory_order_release);
					return true;
				}
				asked = false;
			}
			changed.notify_all();
			return false;
		}

		/** @brief Whether nothing has to be waited for: the thread does not exist yet, or it stands and was not told to go on. */
		bool Stands() const
		{
			const std::scoped_lock lock(mutex);
			return !started || (asked && parked);
		}

		/** @brief Not on the render thread. Returns once the render thread stands, or at once before it exists. */
		void Park()
		{
			std::unique_lock lock(mutex);
			WaitUntilStanding(lock);
		}

		/**
		 * @brief As the game closes: Park, but a thread that waits for the player in a dialog counts as standing from here on, since the
		 * answer may never come. It stays in the dialog until EndClose.
		 */
		void ParkForClose()
		{
			std::unique_lock lock(mutex);
			closes = true;
			WaitUntilStanding(lock);
			closing = true;
		}

		void EndClose()
		{
			{
				const std::scoped_lock lock(mutex);
				closing = false;
			}
			changed.notify_all();
		}

		/** @brief Render thread, between frames: stands while a parker asks. a_beforeStanding runs first, with the lock held. */
		template <class BeforeStanding>
		void StandIfAsked(BeforeStanding&& a_beforeStanding)
		{
			std::unique_lock lock(mutex);
			if (!asked)
				return;
			a_beforeStanding();
			parked = true;
			running.store(false, std::memory_order_release);
			changed.notify_all();
			changed.wait(lock, [&] { return !asked; });
			parked = false;
			running.store(true, std::memory_order_release);
		}

		/** @brief Render thread, inside a frame: around a dialog that waits for the player. */
		void EnterDialog()
		{
			{
				const std::scoped_lock lock(mutex);
				inDialog = true;
			}
			changed.notify_all();
		}

		void LeaveDialog()
		{
			std::unique_lock lock(mutex);
			changed.wait(lock, [&] { return !closing; });
			inDialog = false;
		}

		/** @brief Whether the thread exists and does not stand. Any thread. */
		bool Running() const { return running.load(std::memory_order_acquire); }

	private:
		void WaitUntilStanding(std::unique_lock<std::mutex>& a_lock)
		{
			if (!started)
				return;
			const auto stands = [&] { return parked || (inDialog && closes); };
			do {
				// Set before the test: a thread that stands and was told to go on finds it as it wakes, and stays.
				asked = true;
				changed.wait(a_lock, [&] { return stands() || !asked; });
			} while (!asked || !stands());
		}

		mutable std::mutex mutex;
		std::condition_variable changed;
		bool started = false;
		bool asked = false;
		bool parked = false;
		bool inDialog = false;
		bool closes = false;   // the game is closing
		bool closing = false;  // between ParkForClose and EndClose
		std::atomic<bool> running{ false };
	};
}
