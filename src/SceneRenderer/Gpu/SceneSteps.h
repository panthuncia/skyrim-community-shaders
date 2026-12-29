#pragma once

#include <ORGModuleServices/Async/InboxQueue.h>
#include <ORGModuleServices/Async/SerializedTaskPump.h>

#include <atomic>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

// How a job's scene table gets from the main thread's cut to its readers: the lane makes it, and calls the readers with it.
namespace SceneRenderer::ScenePublish
{
	/** @brief Tests stop a thread at these points. Nothing in the plugin. */
	struct NoStops
	{
		static void At() noexcept {}
	};

	/** @brief A value one thread makes once and others are called with. Nobody can ask or wait for it, so no reader uses it early or blocks. */
	template <class T, class Points = NoStops>
	class Promised
	{
	public:
		using Value = std::shared_ptr<const T>;
		using Reader = std::function<void(const Value&)>;

		Promised() = default;
		Promised(const Promised&) = delete;
		Promised& operator=(const Promised&) = delete;
		~Promised()
		{
			for (Node* node = readers.load(std::memory_order_acquire); node && node != Made();)
				delete std::exchange(node, node->next);
		}

		/** @brief Any thread. a_reader is called here when the value is made already, else on the thread that makes it. */
		void WhenMade(Reader a_reader) const
		{
			// Acquire, here and below: pairs with Make's exchange, so a reader that finds the value made sees it.
			Node* head = readers.load(std::memory_order_acquire);
			Points::At();
			if (head != Made()) {
				auto node = std::make_unique<Node>(Node{ std::move(a_reader), nullptr });
				while (head != Made()) {
					node->next = head;
					// Release: pairs with Make's exchange, which reads the node.
					const bool listed = readers.compare_exchange_strong(head, node.get(), std::memory_order_acq_rel, std::memory_order_acquire);
					Points::At();
					if (listed) {
						(void)node.release();
						return;
					}
				}
				a_reader = std::move(node->reader);
			}
			a_reader(value);
		}

		/** @brief The owner, once. The caller keeps the promise alive until this returns. */
		void Make(Value a_value)
		{
			value = std::move(a_value);
			Points::At();
			// Release: the value is seen by a reader that finds it made. Acquire: the readers listed are seen here.
			Node* node = readers.exchange(Made(), std::memory_order_acq_rel);
			Points::At();
			while (node) {
				const std::unique_ptr<Node> reader(std::exchange(node, node->next));
				reader->reader(value);
			}
		}

	private:
		struct Node
		{
			Reader reader;
			Node* next;
		};
		/** @brief Stands for the list once the value is made. Never followed. */
		static Node* Made() noexcept
		{
			static Node made{ {}, nullptr };
			return &made;
		}

		mutable std::atomic<Node*> readers{ nullptr };
		Value value;  // written before readers becomes Made, read after it was seen so
	};

	/**
	 * @brief The lane: one table for all the cuts that wait, each with a `table` that points to its promise. a_make(cuts) is called after the
	 * cuts were taken, so the table has every write before each of them. False when none waited.
	 */
	template <class Cut, class Make>
	bool ShareTable(org::async::InboxQueue<Cut>& a_cuts, Make&& a_make)
	{
		std::vector<Cut> cuts;
		for (Cut cut; a_cuts.TryPop(cut);)
			cuts.push_back(std::move(cut));
		if (cuts.empty())
			return false;
		const auto table = a_make(std::as_const(cuts));
		// Oldest first: their readers are dispatched in that order.
		for (const auto& cut : cuts)
			cut.table->Make(table);
		return true;
	}

	/**
	 * @brief Runs a_lane here, or asks the thread that runs it for one more pass. Never waits. The lane's own wake may wait behind other jobs.
	 */
	template <class Points = NoStops>
	void RunLaneNow(org::async::SerializedTaskPump& a_lane)
	{
		if (a_lane.TryRunInline())
			return;
		Points::At();
		// The running pass may have looked for work before ours was sent. If it ended meanwhile, the request left a wake that nobody may
		// come for: run it here.
		if (a_lane.Notify()) {
			Points::At();
			(void)a_lane.TryRunInline();
		}
	}
}
