#pragma once

// What the host keeps for each readback region until the run that fills it is done. Pure logic, one thread (the render thread).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace SceneRenderer::Draws
{
	/**
	 * @brief One entry per region. A region's run may never commit again: a rebuilt graph uses other runs, and the CPU pipeline
	 * commits none. So each entry leaves once its own run's GPU work is done, whichever run commits next.
	 */
	template <class T>
	class ArmedRegions
	{
	public:
		void Resize(std::size_t a_regions) { regions.resize(a_regions); }
		std::size_t Size() const { return regions.size(); }

		/** @brief The commit of a_region's run. What the region held before goes. */
		void Arm(std::uint32_t a_region, T a_value) { regions[a_region] = { std::move(a_value), std::nullopt }; }

		/** @brief Takes a region's entry, when its run commits again: the last run is done then. */
		std::optional<T> Take(std::uint32_t a_region)
		{
			if (a_region >= regions.size())
				return std::nullopt;
			return std::exchange(regions[a_region], {}).value;
		}

		/** @brief After the armed runs' submission. a_point is asked once if a region has none yet: the point that retires with those runs. */
		template <class Point>
		void Submitted(Point&& a_point)
		{
			std::optional<std::uint64_t> point;
			for (auto& region : regions)
				if (region.value && !region.point) {
					if (!point)
						point = a_point();
					region.point = point;
				}
		}

		/** @brief Hands over every entry whose point is complete: a_take(region, value). */
		template <class Taker>
		void TakeCompleted(std::uint64_t a_completed, Taker&& a_take)
		{
			for (std::uint32_t r = 0; r < regions.size(); ++r)
				if (regions[r].value && regions[r].point && *regions[r].point <= a_completed) {
					auto value = std::move(*regions[r].value);
					regions[r] = {};
					a_take(r, std::move(value));
				}
		}

		void Clear()
		{
			for (auto& region : regions)
				region = {};
		}

		template <class Visit>
		void ForEach(Visit&& a_visit) const
		{
			for (const auto& region : regions)
				if (region.value)
					a_visit(*region.value);
		}

	private:
		struct Region
		{
			std::optional<T> value;
			std::optional<std::uint64_t> point;  // none until the run was submitted
		};
		std::vector<Region> regions;
	};
}
