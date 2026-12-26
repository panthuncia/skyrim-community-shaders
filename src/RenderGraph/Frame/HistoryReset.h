#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace RenderGraph::Frame
{
	/**
	* @brief Whether the next run of a pass that blends with its own last output must start that history again. A reset is wanted until a run
	* has made it: a break in a frame without a run is still wanted by the next one, and so is a reset whose run was refused or dropped.
	*
	* TemporalHistory also ends a history at every render frame without a run. This one doesn't, for a pass that has no run while the world
	* stands still, as in a paused menu: its history still fits when the menu closes. A frame that draws the world without the pass says so
	* with Stale.
	*
	* Render owner, but for Order, which any thread may serve and let go.
	*/
	class HistoryReset
	{
	public:
		/** @brief What else must be the same for the history to fit: the method and its size. */
		using Key = std::array<std::uint32_t, 4>;

		/** @brief One run's reset. If it goes away unserved, the reset is wanted again. */
		class Order
		{
		public:
			explicit Order(std::shared_ptr<std::atomic<bool>> a_missed) :
				missed(std::move(a_missed)) {}
			~Order()
			{
				if (!served.load(std::memory_order_acquire))
					missed->store(true, std::memory_order_release);
			}
			Order(const Order&) = delete;
			Order& operator=(const Order&) = delete;

			/** @brief The run was made, with its history reset. */
			void Served() { served.store(true, std::memory_order_release); }

		private:
			std::shared_ptr<std::atomic<bool>> missed;
			std::atomic<bool> served{ false };
		};

		/**
		* @brief For a run made now: the reset it must make, or null when it blends with its last output.
		* @param a_breaks The count of history breaks so far, this frame's included (State::HistoryBreaks).
		*/
		std::shared_ptr<Order> Next(const Key& a_key, std::uint32_t a_breaks)
		{
			const Stamp stamp{ a_key, a_breaks };
			const bool lost = missed->exchange(false, std::memory_order_acq_rel);
			if (last == stamp && !lost)
				return nullptr;
			last = stamp;
			return std::make_shared<Order>(missed);
		}

		/** @brief The world was drawn without the pass, so its last output is of an older view. */
		void Stale() { last.reset(); }

	private:
		struct Stamp
		{
			Key key{};
			std::uint32_t breaks = 0;
			bool operator==(const Stamp&) const = default;
		};

		std::optional<Stamp> last;
		std::shared_ptr<std::atomic<bool>> missed = std::make_shared<std::atomic<bool>>(false);
	};
}
