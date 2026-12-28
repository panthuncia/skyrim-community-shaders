#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

// Advanced Skin's file work, off the game and render threads.
namespace SkinFiles
{
	/**
	 * @brief Any thread. Runs a_job on a worker. Jobs run one at a time in the order they were posted, so a read posted after a save
	 * reads what the save wrote. a_job must not throw.
	 */
	void Post(std::function<void()> a_job);

	/** @brief Any thread. Post for a job that writes a player's file: the game's exit waits for it (FinishSaves). */
	void PostSave(std::function<void()> a_job);

	/** @brief Main thread, as the game closes and while the workers still run: waits until every posted save is written. */
	void FinishSaves();

	/** @brief Any thread. Counts the caches' finished loads. Who waits for one asks again when this changes. */
	std::uint64_t FinishedLoads();
	void NoteFinishedLoad();

	/** @brief One job's result. The worker writes value, then sets done. Nothing changes after that. */
	template <class T>
	struct Load
	{
		T value{};
		std::atomic<bool> done{ false };
	};

	/** @brief What a_read makes of each file, read by jobs. One thread side owns a cache; only the loads are shared with the worker. */
	template <class T>
	class Cache
	{
	public:
		using Pointer = std::shared_ptr<const T>;

		explicit Cache(T (*a_read)(const std::string&)) :
			read(a_read) {}

		/**
		 * @brief The newest finished read of a_key, null before the first. Asks for a read when there is none since the last Reload, and
		 * sets a_waiting while one is under way.
		 */
		Pointer Find(const std::string& a_key, bool& a_waiting)
		{
			auto& entry = entries[a_key];
			if (!entry.next || entry.reloads != reloads) {
				entry.reloads = reloads;
				entry.next = std::make_shared<Load<T>>();
				Post([load = entry.next, read = read, key = a_key] {
					// Only this job holds it: a newer read replaced it.
					if (load.use_count() == 1)
						return;
					load->value = read(key);
					load->done.store(true, std::memory_order_release);
					NoteFinishedLoad();
				});
			}
			Adopt(entry);
			a_waiting |= entry.shown != entry.next;
			return entry.shown ? Pointer(entry.shown, &entry.shown->value) : nullptr;
		}

		/** @brief Every file is read again when it is next asked for. The old result stays until the new one is there. */
		void Reload() { ++reloads; }

		/** @brief Drops the results nobody holds. */
		void Prune()
		{
			std::erase_if(entries, [](auto& a_item) {
				auto& entry = a_item.second;
				Adopt(entry);
				// The entry's own two references.
				return entry.shown == entry.next && entry.shown.use_count() == 2;
			});
		}

	private:
		struct Entry
		{
			std::shared_ptr<Load<T>> next;   // the newest read, maybe still under way
			std::shared_ptr<Load<T>> shown;  // the newest finished one
			std::uint64_t reloads = 0;
		};

		static void Adopt(Entry& a_entry)
		{
			if (a_entry.next->done.load(std::memory_order_acquire))
				a_entry.shown = a_entry.next;
		}

		T (*read)(const std::string&);
		std::unordered_map<std::string, Entry> entries;
		std::uint64_t reloads = 0;
	};
}
