#include "SceneRenderer/Scene/EntrySpace.h"

#include <algorithm>

namespace SceneRenderer
{
	namespace
	{
		/** @brief Whether entry e was put in, taken out or written between the snapshots. a_from may be null. */
		bool EntryChanged(const EntrySpace* a_from, const EntrySpace& a_to, std::uint32_t e)
		{
			const bool inFrom = a_from && e < a_from->Capacity() && a_from->entryNodes[e];
			const bool inTo = e < a_to.Capacity() && a_to.entryNodes[e];
			return inFrom != inTo || (inTo && a_from->entryVersion[e] != a_to.entryVersion[e]);
		}
	}

	bool ChangedEntriesByLog(const EntrySpace* a_from, const EntrySpace& a_to, std::vector<std::uint32_t>& a_out)
	{
		if (a_from == &a_to)
			return true;
		if (!a_from || !a_from->changes || !a_to.changes || !a_to.changes->Reaches(a_from->changes->log, a_from->generation)) {
			for (std::uint32_t e = 0, end = std::max(a_to.Capacity(), a_from ? a_from->Capacity() : 0u); e < end; ++e)
				if (EntryChanged(a_from, a_to, e))
					a_out.push_back(e);
			return false;
		}
		// An index written and freed again between the two snapshots is not a change.
		const std::size_t first = a_out.size();
		std::size_t runs = 0;
		for (const auto& run : a_to.changes->runs)
			if (run->generation > a_from->generation) {
				a_out.insert(a_out.end(), run->entries.begin(), run->entries.end());
				++runs;
			}
		if (runs > 1) {
			std::sort(a_out.begin() + std::ptrdiff_t(first), a_out.end());
			a_out.erase(std::unique(a_out.begin() + std::ptrdiff_t(first), a_out.end()), a_out.end());
		}
		a_out.erase(std::remove_if(a_out.begin() + std::ptrdiff_t(first), a_out.end(), [&](std::uint32_t e) { return !EntryChanged(a_from, a_to, e); }), a_out.end());
		return true;
	}
}
