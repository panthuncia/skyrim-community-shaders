#pragma once

// The game half's texcoord values, kept between reads: only what was written since is read again. No engine types: the CPU tests compile it.

#include <ankerl/unordered_dense.h>

#include <array>
#include <cstdint>
#include <vector>

namespace DCLF::Features::TextureTransforms
{
	/** @brief Where a list's entries are, by what they read. An entry with components reads a frame variable, the others their material's texcoords. */
	template <class Material>
	struct EntryIndex
	{
		static constexpr std::uint32_t kEnd = ~0u;
		ankerl::unordered_dense::map<const Material*, std::uint32_t> first;  // each material's first texcoord entry
		std::vector<std::uint32_t> next;                                     // per entry: the material's next one, or kEnd
		std::vector<std::uint32_t> variables;                                // the entries that read a frame variable

		template <class Entry>
		void Build(const std::vector<Entry>& a_entries)
		{
			first.clear();
			variables.clear();
			next.assign(a_entries.size(), kEnd);
			first.reserve(a_entries.size());
			for (std::uint32_t i = 0; i < a_entries.size(); ++i) {
				if (a_entries[i].components) {
					variables.push_back(i);
					continue;
				}
				const auto [it, added] = first.try_emplace(a_entries[i].material, i);
				if (!added) {
					next[i] = next[it->second];
					next[it->second] = i;
				}
			}
		}
	};

	/**
	 * @brief Keeps the texcoord values of the last read. List has entries and their EntryIndex. Records is SceneRenderer::TexcoordRecords, or
	 * what stands for it. A material is read again after a write, until both its buffers hold one value that the reader's flip count sees.
	 */
	template <class List, class Material>
	class TexcoordFollower
	{
	public:
		using Value = std::array<float, 4>;
		using Index = EntryIndex<Material>;

		/** @brief Whether a record was written since the last Read began: the kept values may be old, even at the same flip count. */
		template <class Records>
		bool Written(const Records& a_records) const
		{
			return a_records.Writes() != writes;
		}

		/**
		 * @brief The texcoord entries' values into a_out, as a read of all of them would find them. The other entries' are not written.
		 * @param a_last The list of the last call, or null, and a_values what that call left in its a_out.
		 * @return The materials read, or kMissing when a_list names one without a record: missing.
		 */
		template <class Records>
		std::size_t Read(const List& a_list, const List* a_last, const std::vector<Value>& a_values, std::vector<Value>& a_out, Records& a_records,
			std::uint32_t a_buffer, std::uint64_t a_flips)
		{
			// Before the notes are taken, so a write in between is at worst read twice.
			writes = a_records.Writes();
			a_records.TakeWritten([&](const void* a_material) { again.insert(static_cast<const Material*>(a_material)); });
			if (&a_list == a_last)
				a_out = a_values;
			else
				Carry(a_list, a_last, a_values, a_out);
			rested.clear();
			for (const auto* material : again) {
				const auto it = a_list.index.first.find(material);
				if (it == a_list.index.first.end()) {
					a_records.Forget(material);
					rested.push_back(material);
					continue;
				}
				Value value{};
				const auto read = a_records.Follow(material, a_buffer, a_flips, value);
				using Found = decltype(read);
				if (read == Found::NotHeld) {
					missing = material;
					return kMissing;
				}
				for (std::uint32_t i = it->second; i != Index::kEnd; i = a_list.index.next[i])
					a_out[i] = value;
				if (read == Found::AtRest)
					rested.push_back(material);
			}
			const std::size_t count = again.size();
			for (const auto* material : rested)
				again.erase(material);
			return count;
		}

		static constexpr std::size_t kMissing = ~std::size_t{ 0 };
		const Material* missing = nullptr;

	private:
		/** @brief The values of the entries both lists have. The materials of the others are read. */
		void Carry(const List& a_list, const List* a_last, const std::vector<Value>& a_values, std::vector<Value>& a_out)
		{
			const auto& entries = a_list.entries;
			a_out.resize(entries.size());
			std::size_t at = 0;  // the entry of a_last that mostly follows: a list differs from the last one by a few entries
			for (std::size_t i = 0; i < entries.size(); ++i) {
				const auto& entry = entries[i];
				if (entry.components)
					continue;
				if (a_last) {
					const auto& before = a_last->entries;
					while (at < before.size() && before[at].components)
						++at;
					if (at >= before.size() || before[at].material != entry.material) {
						const auto it = a_last->index.first.find(entry.material);
						at = it != a_last->index.first.end() ? it->second : before.size();
					}
					if (at < before.size()) {
						a_out[i] = a_values[at++];
						continue;
					}
				}
				again.insert(entry.material);
			}
		}

		std::uint64_t writes = 0;  // the records' count when the last Read began
		// To read at the next call: written since, or not at rest at the last read.
		ankerl::unordered_dense::set<const Material*> again;
		std::vector<const Material*> rested;
	};
}
