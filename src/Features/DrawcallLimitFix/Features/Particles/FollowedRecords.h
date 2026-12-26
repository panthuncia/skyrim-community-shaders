#pragma once

// The records of the geometries the engine's update writers capture, found by address without a lock.

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace DCLF::Features
{
	/**
	 * @brief Records by geometry address: one producer follows, prunes and publishes them, and writers on any thread look them up.
	 *
	 * The table the writers read is immutable and republished on change. Writers count themselves in, so a replaced table or a retired
	 * record is freed only after the count is seen at zero. Neither side waits, and no engine reference is held.
	 */
	template <class Record>
	class FollowedRecords
	{
	public:
		/** @brief A record no run followed for this many runs leaves the table. */
		static constexpr std::uint32_t kPruneRuns = 8;

		/** @brief A writer's lookup. The record stays alive while this does. */
		class Lookup
		{
		public:
			Lookup(FollowedRecords& a_owner, const void* a_key) :
				owner(a_owner)
			{
				// Count in before reading the table. A replaced table is not freed until EndRun sees the count at zero.
				owner.writersInside.fetch_add(1, std::memory_order_seq_cst);
				if (const Table* table = owner.current.load(std::memory_order_seq_cst))
					record = table->Find(a_key);
			}
			~Lookup() { owner.writersInside.fetch_sub(1, std::memory_order_seq_cst); }
			Lookup(const Lookup&) = delete;
			Lookup& operator=(const Lookup&) = delete;

			Record* record = nullptr;  // null: not followed

		private:
			FollowedRecords& owner;
		};

		/** @brief a_key's record, followed from now on. Null without a key. Producer only. */
		Record* Follow(const void* a_key)
		{
			if (!a_key)
				return nullptr;
			auto& entry = records[a_key];
			if (!entry.record) {
				entry.record = std::make_unique<Record>();
				dirty = true;
			}
			entry.listedRun = Runs() + 1;
			return entry.record.get();
		}

		/** @brief Prunes records, publishes a changed table and frees what no writer can hold. Producer, after its items. */
		void EndRun()
		{
			const std::uint32_t run = Runs() + 1;
			for (auto it = records.begin(); it != records.end();) {
				if (run - it->second.listedRun > kPruneRuns) {
					retired.push_back(std::move(it->second.record));
					it = records.erase(it);
					dirty = true;
					pruned.fetch_add(1, std::memory_order_relaxed);
				} else {
					++it;
				}
			}
			bool replaced = false;
			if (dirty) {
				auto table = std::make_unique<Table>();
				if (!records.empty()) {
					table->entries.resize(std::bit_ceil(records.size() * 2));
					const std::size_t mask = table->entries.size() - 1;
					for (const auto& [key, entry] : records) {
						std::size_t i = Mix(key) & mask;
						while (table->entries[i].first)
							i = (i + 1) & mask;
						table->entries[i] = { key, entry.record.get() };
					}
				}
				current.store(table.get(), std::memory_order_seq_cst);
				tables.push_back(std::move(table));
				dirty = false;
				replaced = true;
				published.fetch_add(1, std::memory_order_relaxed);
			}
			// With no writer inside after the store, every later writer reads the newest table, so older tables and retired records are free.
			if ((replaced || tables.size() > 1 || !retired.empty()) && writersInside.load(std::memory_order_seq_cst) == 0) {
				if (tables.size() > 1)
					tables.erase(tables.begin(), tables.end() - 1);
				retired.clear();
			}
			followed.store(static_cast<std::uint32_t>(records.size()), std::memory_order_relaxed);
			waiting.store(static_cast<std::uint32_t>(retired.size() + (tables.empty() ? 0 : tables.size() - 1)), std::memory_order_relaxed);
			runs.store(run, std::memory_order_relaxed);
		}

		/** @brief The runs ended so far. Any thread. */
		std::uint32_t Runs() const { return runs.load(std::memory_order_relaxed); }

		std::atomic<std::uint64_t> published{ 0 }, pruned{ 0 };  // since the report last took them
		std::atomic<std::uint32_t> waiting{ 0 };                 // retired records and replaced tables at the last run's end
		std::atomic<std::uint32_t> followed{ 0 };                // the records at the last run's end

	private:
		struct Entry
		{
			std::unique_ptr<Record> record;
			std::uint32_t listedRun = 0;
		};

		static std::uint64_t Mix(const void* a_pointer)
		{
			auto value = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_pointer));
			value ^= value >> 33;
			value *= 0xff51afd7ed558ccdull;
			value ^= value >> 33;
			return value;
		}

		struct Table
		{
			std::vector<std::pair<const void*, Record*>> entries;  // a power of two, at most half full
			Record* Find(const void* a_key) const
			{
				if (entries.empty())
					return nullptr;
				const std::size_t mask = entries.size() - 1;
				for (std::size_t i = Mix(a_key) & mask;; i = (i + 1) & mask) {
					const auto& [key, record] = entries[i];
					if (key == a_key)
						return record;
					if (!key)
						return nullptr;
				}
			}
		};

		std::atomic<const Table*> current{ nullptr };
		std::atomic<std::uint32_t> writersInside{ 0 };
		std::unordered_map<const void*, Entry> records;
		std::vector<std::unique_ptr<const Table>> tables;  // the published one last; the older ones until no writer can hold them
		std::vector<std::unique_ptr<Record>> retired;
		bool dirty = false;
		std::atomic<std::uint32_t> runs{ 0 };
	};
}
