// The foliage check (CS_DCLF_FOLIAGE_CHECK): what the lighting from IDs counted against the raster draws of the same frames.

#include "Features/DrawcallLimitFix/Features/Foliage/Foliage.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Gpu/Pipelines/FoliageVisibility.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Observe/Hooks.h"

#include <algorithm>
#include <array>
#include <bit>
#include <string>

namespace DCLF::Features::Foliage
{
	namespace
	{
		/**
		 * @brief Adds a colour run's counts to the sums, and logs them every kCheckedFrames frames that show trees. Every frame counts, so a
		 * scene drawn slowly or for a moment is checked too.
		 */
		void NoteFoliageCounts(const DCLF::Diagnostics::CullLatchWritten& a_written)
		{
			if (!a_written.counts)
				return;
			const auto& words = *a_written.counts;
			using namespace Draws;
			constexpr std::uint32_t kCheckedFrames = 30;
			static std::uint32_t frames = 0;
			static std::array<std::uint64_t, kCountWords> sums{};
			static std::array<float, 8> largest{};
			if (!words[kCountFoliageCheckedWord])
				return;
			for (std::size_t w = 0; w < sums.size(); ++w)
				sums[w] += words[w];
			for (std::size_t t = 0; t < largest.size(); ++t)
				largest[t] = std::max(largest[t], std::bit_cast<float>(words[kCountFoliageLargestWord + t]));
			if (words[kCountFoliageCheckedWord] != words[kCountFoliagePixelsWord])
				logger::error("[DCLF] foliage lists: {} pixels counted but {} lit, so some are listed twice and others not at all", words[kCountFoliagePixelsWord], words[kCountFoliageCheckedWord]);
			if (++frames < kCheckedFrames)
				return;
			const auto checked = sums[kCountFoliageCheckedWord], hidden = sums[kCountFoliageHiddenWord];
			logger::info("[DCLF] foliage ID check: {} pixels in {} frames, {} outside the triangle they name, {} left out though they show, of {} left out as hidden",
				checked, frames, sums[kCountFoliageOutsideWord], sums[kCountFoliageMissedWord], hidden);
			// The motion's in pixels, the others' relative.
			const double compared = static_cast<double>(std::max<std::uint64_t>(checked - std::min(hidden, checked), 1));
			// The hardware samples the raster draws' derivatives and the compute's gradients with small differences. More than this, over
			// enough pixels, is an input that is wrong.
			constexpr double kMostApart = 0.10, kEnoughPixels = 10000.0;
			std::string line, apart;
			for (std::size_t t = 0; t < largest.size(); ++t) {
				if (compared >= kEnoughPixels && sums[kCountFoliageDiffersWord + t] > kMostApart * compared)
					apart += fmt::format(" {}", t);
				line += fmt::format("{}{:.3f}% differ, mean {:.5f}, largest {:.3f}", t ? "; " : "", 100.0 * sums[kCountFoliageDiffersWord + t] / compared,
					sums[kCountFoliageDifferenceWord + t] / 1024.0 / compared, largest[t]);
			}
			logger::info("[DCLF] foliage against raster, by target: {}", line);
			if (!apart.empty())
				logger::error("[DCLF] foliage light: more than {:.0f}% of the pixels differ from the raster draws' in target{}", 100.0 * kMostApart, apart);
			frames = 0;
			sums = {};
			largest = {};
		}
	}

	void InstallCheck()
	{
		if (FoliageVisibility::Checked())
			DCLF::Diagnostics::Subscribe<DCLF::Diagnostics::CullLatchWritten>(&NoteFoliageCounts);
	}
}
