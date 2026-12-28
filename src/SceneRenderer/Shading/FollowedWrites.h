#pragma once

// The bookkeeping behind a plugin that goes on storing into the materials it gave (Api/MaterialWrites.h, BeginRepeatedWriter), without
// an engine type, so a test runs it.

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace SceneRenderer::MaterialWrites
{
	/** @brief What a material and its property held when they were last compared. */
	struct ValuesSeen
	{
		std::uint64_t material = 0;
		std::uint64_t property = 0;
		bool operator==(const ValuesSeen&) const = default;
	};

	/** @brief The properties one writer gave a material, each held by a_Held. One thread. */
	template <class Held>
	class FollowedWrites
	{
	public:
		/** @brief The writer gave a_property a material, and the scene work was sent a_seen. */
		void Follow(Held a_property, const ValuesSeen& a_seen)
		{
			const auto it = std::ranges::find(entries, a_property, &Entry::property);
			if (it != entries.end())
				it->seen = a_seen;
			else
				entries.push_back({ std::move(a_property), a_seen });
		}

		/**
		 * @brief After the writer ran. a_unused(property) says only this list still holds it: it goes to a_drop. Of the others, each whose
		 * a_read(property) differs from what was last seen goes to a_moved(property, before, now).
		 */
		template <class Unused, class Read, class Moved, class Drop>
		void Compare(Unused&& a_unused, Read&& a_read, Moved&& a_moved, Drop&& a_drop)
		{
			DropUnused(a_unused, a_drop);
			for (auto& entry : entries) {
				const ValuesSeen now = a_read(entry.property);
				if (now != entry.seen) {
					a_moved(entry.property, entry.seen, now);
					entry.seen = now;
				}
			}
		}

		/** @brief Gives each property that only this list still holds (a_unused) to a_drop. */
		template <class Unused, class Drop>
		void DropUnused(Unused&& a_unused, Drop&& a_drop)
		{
			std::erase_if(entries, [&](Entry& a_entry) {
				if (!a_unused(a_entry.property))
					return false;
				a_drop(std::move(a_entry.property));
				return true;
			});
		}

		std::size_t Size() const { return entries.size(); }

	private:
		struct Entry
		{
			Held property;
			ValuesSeen seen;
		};
		std::vector<Entry> entries;
	};
}
