#pragma once

// How big the scene's largest growable tables are made, and when they get smaller. No GPU objects.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include <ORGModuleServices/ElasticCapacity.h>
#include <ORGModuleServices/GrowthPolicy.h>

namespace SceneRenderer::Draws::TableSizes
{
	/**
	 * @brief A table's growth and its shrink. A new version holds the need and a_headroomPercent more. The table shrinks when a new version
	 * would be clearly smaller, and only when its owner's event allows it (Ask).
	 */
	struct Rule
	{
		std::uint32_t headroomPercent = 0;
		std::uint64_t least = 1;
		std::uint32_t shrinkAtPercent = 0;  // the need, in percent of the capacity, at or below which the table may shrink

		constexpr org::services::GrowthPolicy Growth() const { return org::services::GrowthPolicy::Headroom(headroomPercent, least); }
		/** @brief The buffer set's policy. It shrinks at the first ask it sees below the line, because Ask already waited for the event. */
		constexpr org::services::ShrinkPolicy Shrink() const { return org::services::ShrinkPolicy::WhenBelow(shrinkAtPercent, std::chrono::milliseconds{ 0 }, 1); }
		/** @brief The capacity of a new version made for a_need. */
		constexpr std::uint64_t Fresh(std::uint64_t a_need) const { return Growth().Next(0, a_need); }
		/** @brief Whether a table of a_held units is large enough for a_need to shrink. */
		constexpr bool Low(std::uint64_t a_held, std::uint64_t a_need) const
		{
			return a_need <= a_held / 100 * shrinkAtPercent + a_held % 100 * shrinkAtPercent / 100 && Fresh(a_need) < a_held;
		}
	};

	/** @brief What to require of a table. Without permission to shrink it is at least what the table holds, which keeps the version. */
	constexpr std::uint64_t Ask(std::uint64_t a_held, std::uint64_t a_need, bool a_mayShrink)
	{
		return a_mayShrink ? a_need : std::max(a_held, a_need);
	}

	/** @brief Whether a_bytes fit beside a_used, so that a table can have its second version while the first is still read. */
	constexpr bool Fits(std::uint64_t a_used, std::uint64_t a_most, std::uint64_t a_bytes)
	{
		return a_used <= a_most && a_bytes <= a_most - a_used;
	}

	/**
	 * @brief The index pool, in 16-bit indices. The need already has PoolSlack, so a new pool is about a quarter larger than what it holds. It
	 * grows again when the indices have grown by an eighth, and shrinks when they fell by a quarter.
	 */
	inline constexpr Rule kIndexPool{ .headroomPercent = 12, .least = 2, .shrinkAtPercent = 66 };

	/** @brief The grass instance tables, in instance slots. */
	inline constexpr Rule kGrassInstances{ .headroomPercent = 25, .least = 1024, .shrinkAtPercent = 60 };

	/**
	 * @brief Pays for a shrink that copies the whole table. It is due once half as many units as the copy moves arrived while the table was
	 * too large, so shrinks never copy more than twice what the cells being crossed bring in.
	 */
	struct Turnover
	{
		std::uint64_t held = 0;     // the capacity `arrived` counts for
		std::uint64_t arrived = 0;  // units that came in while the need stayed low

		/** @brief One publication: a_arrived new units, a_live units in the table now. */
		constexpr bool Due(const Rule& a_rule, std::uint64_t a_held, std::uint64_t a_need, std::uint64_t a_live, std::uint64_t a_arrived)
		{
			if (a_held != held || !a_rule.Low(a_held, a_need)) {
				held = a_held;
				arrived = 0;
				return false;
			}
			arrived += a_arrived;
			return arrived >= a_live / 2;
		}
	};

	/** @brief The posed foliage vertices, in pose groups: steps of this many. a_most is the largest number a shader may use. */
	inline constexpr std::uint32_t kPoseGroupStep = 2048;
	constexpr std::uint32_t PoseGroupsFor(std::uint32_t a_wanted, std::uint32_t a_most)
	{
		// A quarter more, so that turning the camera does not pass the size at once.
		const std::uint64_t room = std::uint64_t(a_wanted) + a_wanted / 4;
		return static_cast<std::uint32_t>(std::min<std::uint64_t>(std::max<std::uint64_t>((room + kPoseGroupStep - 1) / kPoseGroupStep, 1) * kPoseGroupStep, a_most));
	}

	/** @brief The posed vertices' table is asked for in PoseGroupsFor's sizes, so it needs no headroom. */
	inline constexpr Rule kPosedFoliage{ .headroomPercent = 0, .least = 1, .shrinkAtPercent = 75 };

	/** @brief The pose groups to hold, from what the frames wanted. It grows when they come near the size, and shrinks after a load. */
	struct PoseDemand
	{
		std::uint32_t groups = kPoseGroupStep;
		std::uint32_t last = 0;  // what the frame before wanted
		std::uint32_t peak = 0;  // the most wanted since the last load began
		std::uint64_t load = 0;  // the load epoch of `peak`
		std::uint32_t left = 0;  // the peak of the place before
		bool arrived = false;    // from the first frame after a load until its size is decided

		/**
		 * @brief Takes what a frame wanted. After a camera cut one frame has no depth to hide objects with and wants far more than the view
		 * needs, so what two frames in a row wanted counts. The raster draws take what such a frame has no room for. A new size is taken
		 * only when a_fits(groups) says that it fits beside the present one. Otherwise the size stays, and the next frame asks again.
		 * Returns whether the size moved.
		 */
		template <class FitsIn>
		constexpr bool Note(std::uint32_t a_wanted, std::uint64_t a_load, std::uint32_t a_most, FitsIn&& a_fits)
		{
			const std::uint32_t steady = std::min(a_wanted, std::exchange(last, a_wanted));
			std::uint32_t target = PoseGroupsFor(steady, a_most);
			bool move = steady > groups - groups / 8 && target > groups;
			if (load != a_load) {
				// The frame before was of the place that was left. The next one is the second of this place, and decides.
				load = a_load;
				left = std::exchange(peak, 0);
				arrived = true;
				return false;
			}
			if (arrived) {
				target = std::max(target, PoseGroupsFor(left, a_most));
				move = move || target <= groups / 4 * 3;
			}
			peak = std::max(peak, steady);
			// A shrink that does not fit is asked for again too.
			if (move && !a_fits(target))
				return false;
			arrived = false;
			if (!move)
				return false;
			groups = target;
			return true;
		}
	};
}
