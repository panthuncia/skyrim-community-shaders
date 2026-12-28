#pragma once

#include <Render/Runtime/PushStack.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

// When a block that background readers may still hold can be freed. Free of engine types, so a CPU test covers it
// (tests/DrawcallLimitFixCPU/DeferredFreesTests.cpp). No thread waits for another here.
namespace EngineFixes
{
	/** @brief The epoch each reader thread's current run began in. */
	class ReaderEpochs
	{
	public:
		static constexpr std::size_t kSlots = 8;

		ReaderEpochs()
		{
			for (auto& slot : slots)
				slot.store(kIdle, std::memory_order_relaxed);
		}

		/** @brief A slot for the calling thread to keep, or -1 when all are taken. */
		int Claim()
		{
			const auto claimed = slotsClaimed.fetch_add(1, std::memory_order_relaxed);
			return claimed < kSlots ? static_cast<int>(claimed) : -1;
		}

		/** @brief Reader: a run begins. False for a run inside another one, which must not call End. */
		bool Begin(int a_slot)
		{
			auto& slot = slots[a_slot];
			if (slot.load(std::memory_order_relaxed) != kIdle)
				return false;
			slot.exchange(epoch.load(std::memory_order_seq_cst), std::memory_order_seq_cst);  // xchg: before the run's loads
			return true;
		}

		/** @brief Reader: the run Begin returned true for is over. */
		void End(int a_slot) { slots[a_slot].store(kIdle, std::memory_order_release); }

		/** @brief After a block was unlinked: its stamp. A run that begins later cannot find the block. */
		std::uint64_t Stamp() { return epoch.fetch_add(1, std::memory_order_seq_cst); }

		/** @brief True while a run that began at or before a_stamp may still be going. */
		bool Covered(std::uint64_t a_stamp) const
		{
			for (const auto& slot : slots)
				if (slot.load(std::memory_order_seq_cst) <= a_stamp)
					return true;
			return false;
		}

	private:
		static constexpr std::uint64_t kIdle = UINT64_MAX;

		std::atomic<std::uint64_t> epoch{ 1 };
		std::array<std::atomic<std::uint64_t>, kSlots> slots;
		std::atomic<std::uint32_t> slotsClaimed{ 0 };
	};

	/**
	 * @brief The blocks that wait for the runs that may hold them, a lock-free stack. Entry has `Entry* next` and `std::uint64_t stamp`.
	 * Only the dropping threads touch it, never a reader, which shares only the epochs with them. Only whole chains are pushed and only
	 * the whole stack is taken, never one entry: a push links to whatever the head is when its exchange succeeds, so a head freed and
	 * allocated again in between does no harm (no ABA). What is left at process end stays: the entries hold engine blocks, which nothing
	 * may free then.
	 */
	template <class Entry>
	class DeferredFrees
	{
	public:
		/** @brief The release publishes the entry, and the drop it stands for, to the thread that takes it. */
		void Push(std::unique_ptr<Entry> a_entry)
		{
			auto* entry = a_entry.release();
			pending.PushChain(entry, entry);
		}

		/**
		 * @brief Takes the whole stack, calls a_free(Entry&) for the entries no running reader can still hold, and pushes the rest back.
		 * Each entry is this thread's alone in between; a drain that runs meanwhile does not see it and leaves it to the next one.
		 *
		 * Why a free is safe: say a run found the block. Its Begin's exchange came before that read, and the read came before the unlink was
		 * visible, so the exchange came before the unlink, which came before Stamp's increment and the push. Taking the entry (acquire,
		 * against the push's release) puts the slot loads below after all of them, on whichever thread drains. So the loads see the run's
		 * epoch, which is at most the stamp and keeps the entry, or what the reader stored there later. That is kIdle or a later run's epoch,
		 * stored after the run's last read, and the load acquires it, so the free comes after that read. The exchange and the increment are
		 * locked instructions, which keep the engine's plain accesses around them on their side on x86.
		 */
		template <class Free>
		void Drain(const ReaderEpochs& a_epochs, Free&& a_free)
		{
			Entry *first = nullptr, *last = nullptr;
			for (auto* entry = pending.TakeAll(); entry;) {
				auto* next = entry->next;
				if (a_epochs.Covered(entry->stamp)) {
					entry->next = first;
					first = entry;
					if (!last)
						last = entry;
				} else {
					a_free(*entry);
					delete entry;
				}
				entry = next;
			}
			if (first)
				pending.PushChain(first, last);
		}

	private:
		org::runtime::IntrusiveStack<Entry, &Entry::next, org::runtime::QueueTeardown::Leak> pending;
	};
}
