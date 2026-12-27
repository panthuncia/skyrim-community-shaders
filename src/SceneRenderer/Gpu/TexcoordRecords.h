#pragma once

// The texcoord records: the two TexcoordOffset buffers of each material DCLF holds, as their writers published them. No engine types: the
// CPU tests compile it.

#include "SceneRenderer/EngineAccess/Capture/PushStack.h"

#include <ankerl/unordered_dense.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>

namespace SceneRenderer
{
	/**
	 * @brief The Lighting float controller's types above 0x13 and the effect float controller's types from 6 write one texcoord component
	 * into buffer (index ^ flip mode), the one readers do not read until the next flip. Each publish keeps both buffers and the flip
	 * count it ran under. A reader that captured the index with a flip count takes the newest record stamped at or before that count:
	 * that record's buffer at the index holds the value the index named then, even while the next step's controllers write. Two records a
	 * material are kept, so a reader one flip behind the controllers still finds its record.
	 *
	 * A history lives from the first reference DCLF takes on the material to the last it gives back. Nothing can free the material in
	 * between, so its address names no other one, and the last record of a controller that stopped stays right.
	 *
	 * One reader may follow the records: it reads a material again only after a write, and until the material is at rest.
	 */
	class TexcoordRecords
	{
	public:
		using Value = std::array<float, 4>;  // offset x, y, scale x, y

		struct Record
		{
			std::uint64_t flips = 0;  // the flip count at the publish; 0 for none
			std::array<Value, 2> values{};

			bool AtRest() const { return std::memcmp(&values[0], &values[1], sizeof(Value)) == 0; }
		};

		/** @brief What a read found. */
		enum class Read : std::uint8_t
		{
			NotHeld,  // no history
			Moving,   // the next flip can name another value
			AtRest    // every later read finds the same value until the next write
		};

		/** @brief a_read gives the material's Record. It runs under the history's lock, so a later read never ends up under an earlier one. */
		template <class ReadFn>
		void Hold(const void* a_material, ReadFn&& a_read)
		{
			auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			auto& history = shard.materials[a_material];
			if (++history.references == 1) {
				history.newest = a_read();
				NoteWritten(history, a_material);
			}
		}

		/** @brief A write to the material. One without a history has no reader. The reference that starts it reads what this write left. */
		template <class ReadFn>
		void Publish(const void* a_material, ReadFn&& a_read)
		{
			auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			const auto it = shard.materials.find(a_material);
			if (it == shard.materials.end())
				return;
			auto& history = it->second;
			const Record record = a_read();
			auto& newest = history.newest;
			const bool same = std::memcmp(newest.values.data(), record.values.data(), sizeof(record.values)) == 0;
			if (same && (newest.flips == record.flips || record.AtRest()))
				return;
			// Another component's controller in the same step only makes the newest record grow.
			if (newest.flips != record.flips)
				history.older = newest;
			newest = record;
			NoteWritten(history, a_material);
		}

		void Release(const void* a_material)
		{
			auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			if (const auto it = shard.materials.find(a_material); it != shard.materials.end() && --it->second.references == 0) {
				// The follower finds no history then, which a list that still names the material must not have.
				NoteWritten(it->second, a_material);
				shard.materials.erase(it);
			}
		}

		/** @brief The value in buffer a_buffer for a reader that captured it at a_flips. False without a history. */
		bool At(const void* a_material, std::uint32_t a_buffer, std::uint64_t a_flips, Value& a_out) const
		{
			const auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			return At(shard, a_material, a_buffer, a_flips, a_out);
		}

		/** @brief At that never waits for a writer. False while one holds the record. a_held: At's answer. */
		bool TryAt(const void* a_material, std::uint32_t a_buffer, std::uint64_t a_flips, Value& a_out, bool& a_held) const
		{
			const auto& shard = ShardOf(a_material);
			std::unique_lock guard(shard.lock, std::try_to_lock);
			if (!guard)
				return false;
			a_held = At(shard, a_material, a_buffer, a_flips, a_out);
			return true;
		}

		/** @brief Whether the newest record holds different values in its two buffers. */
		bool BuffersDiffer(const void* a_material) const
		{
			const auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			const auto it = shard.materials.find(a_material);
			return it != shard.materials.end() && !it->second.newest.AtRest();
		}

		/**
		 * @brief Counts the writes, so that the follower can ask for news without a read. A material it reads again anyway is noted no more
		 * than once, but each write to it counts. A write counted here is found by a TakeWritten and Follow after it.
		 */
		std::uint64_t Writes() const { return writes.load(std::memory_order_acquire); }

		/**
		 * @brief The follower: a_visit(material) for the histories started, written or ended since it last read them. One may come twice. A
		 * write that has returned is seen.
		 */
		template <class Visit>
		void TakeWritten(Visit&& a_visit)
		{
			written.Drain([&](const void*&& a_material) { a_visit(a_material); });
		}

		/** @brief The follower's At. After Moving it must read the material again at its next step: no write names it before that. */
		Read Follow(const void* a_material, std::uint32_t a_buffer, std::uint64_t a_flips, Value& a_out)
		{
			auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			if (!At(shard, a_material, a_buffer, a_flips, a_out))
				return Read::NotHeld;
			auto& history = shard.materials.find(a_material)->second;
			history.noted = history.newest.flips > a_flips || !history.newest.AtRest();
			return history.noted ? Read::Moving : Read::AtRest;
		}

		/** @brief The follower no longer wants the material: its next write names it again. */
		void Forget(const void* a_material)
		{
			auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			if (const auto it = shard.materials.find(a_material); it != shard.materials.end())
				it->second.noted = false;
		}

		/** @brief At for a check of what the follower kept. False without a history, and for a material the follower will read again anyway. */
		bool AtForCheck(const void* a_material, std::uint32_t a_buffer, std::uint64_t a_flips, Value& a_out) const
		{
			const auto& shard = ShardOf(a_material);
			std::scoped_lock guard(shard.lock);
			const auto it = shard.materials.find(a_material);
			return it != shard.materials.end() && !it->second.noted && At(shard, a_material, a_buffer, a_flips, a_out);
		}

		std::uint64_t TooNew() const { return tooNew.load(std::memory_order_relaxed); }
		std::uint64_t Missing() const { return missing.load(std::memory_order_relaxed); }

	private:
		struct History
		{
			Record newest, older;
			std::uint32_t references = 0;  // DCLF's, on the material
			bool noted = false;            // the follower has the material in written, or reads it at its next step
		};
		struct Shard
		{
			mutable std::mutex lock;
			ankerl::unordered_dense::map<const void*, History> materials;
		};
		static constexpr std::size_t kShards = 64;

		static std::size_t ShardIndex(const void* a_material) { return (reinterpret_cast<std::uintptr_t>(a_material) >> 6) % kShards; }
		Shard& ShardOf(const void* a_material) { return shards[ShardIndex(a_material)]; }
		const Shard& ShardOf(const void* a_material) const { return shards[ShardIndex(a_material)]; }

		/** @brief Under the shard's lock, after the write: whoever takes the note finds the record. */
		void NoteWritten(History& a_history, const void* a_material)
		{
			if (!std::exchange(a_history.noted, true))
				written.Push(a_material);
			writes.fetch_add(1, std::memory_order_release);
		}

		/** @brief Under the shard's lock. */
		bool At(const Shard& a_shard, const void* a_material, std::uint32_t a_buffer, std::uint64_t a_flips, Value& a_out) const
		{
			const auto it = a_shard.materials.find(a_material);
			if (it == a_shard.materials.end()) {
				missing.fetch_add(1, std::memory_order_relaxed);
				return false;
			}
			const auto& history = it->second;
			const Record* record = &history.newest;
			if (history.newest.flips > a_flips) {
				if (history.older.flips)
					record = &history.older;
				// The reader is behind every record kept: the oldest is the nearest.
				if (record->flips > a_flips)
					tooNew.fetch_add(1, std::memory_order_relaxed);
			}
			a_out = record->values[a_buffer & 1];
			return true;
		}

		std::array<Shard, kShards> shards;
		PushStack<const void*> written;
		std::atomic<std::uint64_t> writes{ 0 };
		// Reads behind both records, and reads of a material with no history.
		mutable std::atomic<std::uint64_t> tooNew{ 0 }, missing{ 0 };
	};
}
