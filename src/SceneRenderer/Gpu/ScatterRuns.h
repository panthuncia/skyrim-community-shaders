#pragma once

// What one upload of a kept array sends: runs of its rows that lie apart, and patches laid over the staged copy.

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <span>
#include <vector>

namespace SceneRenderer::ScatterRuns
{
	/**
	 * @brief Adds the places of a_patches to a_runs, so every patched byte is sent once, as part of a run. Ranges at most a_gap bytes apart
	 * become one, since the rows between them are current in a_rows, the array's first byte. Both are sorted and disjoint, and so are the
	 * runs afterwards.
	 */
	template <class Range>
	void Join(std::vector<Range>& a_runs, std::span<const Range> a_patches, const std::byte* a_rows, std::size_t a_gap)
	{
		const auto middle = static_cast<std::ptrdiff_t>(a_runs.size());
		a_runs.insert(a_runs.end(), a_patches.begin(), a_patches.end());
		std::ranges::inplace_merge(a_runs, a_runs.begin() + middle, {}, &Range::dstOffset);
		std::size_t kept = 0;
		for (std::size_t i = 0; i < a_runs.size(); ++i) {
			const std::size_t first = a_runs[i].dstOffset, end = first + a_runs[i].size;
			if (kept && first <= a_runs[kept - 1].dstOffset + a_runs[kept - 1].size + a_gap)
				a_runs[kept - 1].size = (std::max)(a_runs[kept - 1].size, end - a_runs[kept - 1].dstOffset);
			else
				a_runs[kept++] = { a_rows + first, end - first, first };
		}
		a_runs.erase(a_runs.begin() + static_cast<std::ptrdiff_t>(kept), a_runs.end());
	}

	/**
	 * @brief Copies the part of a_patches that lies in [a_first, a_first + a_bytes) of the array to a_staged, which holds those bytes. a_next is
	 * the first patch not passed yet, for runs visited in order.
	 */
	template <class Range>
	void Patch(std::byte* a_staged, std::size_t a_first, std::size_t a_bytes, std::span<const Range> a_patches, std::size_t& a_next)
	{
		const std::size_t end = a_first + a_bytes;
		for (; a_next < a_patches.size() && a_patches[a_next].dstOffset < end; ++a_next) {
			const auto& patch = a_patches[a_next];
			const std::size_t from = (std::max)(patch.dstOffset, a_first), to = (std::min)(patch.dstOffset + patch.size, end);
			if (from < to)
				std::copy_n(static_cast<const std::byte*>(patch.data) + (from - patch.dstOffset), to - from, a_staged + (from - a_first));
			// The rest is in the next piece.
			if (patch.dstOffset + patch.size > end)
				return;
		}
	}
}
