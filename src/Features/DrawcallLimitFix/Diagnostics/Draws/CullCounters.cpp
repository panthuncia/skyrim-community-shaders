// The culling's counters, always on. Every colour execution's count words go to the cull history, and every 120th epoch's to the
// statistics.

#include "CullHistory.h"
#include "DrawsState.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "State.h"

#include <Render/RunReadback.h>
#include <bit>

namespace DCLF::Diagnostics
{
	namespace
	{
		/** @brief A colour sample, armed after its epoch. Its words come with its region's next colour commit. */
		struct ColourSample
		{
			std::uint32_t region = 0;
			bool read = false;
			std::array<std::uint32_t, Draws::kCountWords> words{};
		};

		/** @brief Render thread. Never destroyed, so nothing is released at exit. */
		struct CullCounterState
		{
			// The colour commit's readback region. ReadCullCounters arms a sample with it after the epoch.
			std::uint32_t colourRegion = org::RunReadback::kNoRegion;
			std::optional<ColourSample> sample;
			std::uint32_t epochs = 0;
			// The cull history's row for each region's last execution, which gets its words at the region's next colour commit.
			std::vector<std::optional<CullHistory::CounterRow>> historyPending;
		};
		CullCounterState& State()
		{
			static auto* state = new CullCounterState();
			return *state;
		}

		/**
		 * @brief The foliage check (CS_DCLF_FOLIAGE_CHECK): adds a colour commit's counts to the sums, and logs them every
		 * kCheckedFrames frames that show trees. Every frame counts, so a scene drawn slowly or for a moment is checked too.
		 */
		void NoteFoliageCheck(const std::array<std::uint32_t, Draws::kCountWords>& a_words)
		{
			using namespace Draws;
			constexpr std::uint32_t kCheckedFrames = 30;
			static std::uint32_t frames = 0;
			static std::array<std::uint64_t, kCountWords> sums{};
			static std::array<float, 8> largest{};
			if (!a_words[kCountFoliageCheckedWord])
				return;
			for (std::size_t w = 0; w < sums.size(); ++w)
				sums[w] += a_words[w];
			for (std::size_t t = 0; t < largest.size(); ++t)
				largest[t] = std::max(largest[t], std::bit_cast<float>(a_words[kCountFoliageLargestWord + t]));
			if (a_words[kCountFoliageCheckedWord] != a_words[kCountFoliagePixelsWord])
				logger::error("[DCLF] foliage lists: {} pixels counted but {} lit, so some are listed twice and others not at all", a_words[kCountFoliagePixelsWord], a_words[kCountFoliageCheckedWord]);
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

		/** @brief Hands the region's last execution to the cull history, and holds this one's row until the region comes round again. */
		void NoteHistory(CullCounterState& a_counters, const CullLatchWritten& a_written)
		{
			auto& pending = a_counters.historyPending;
			if (a_written.countRegion >= pending.size())
				pending.resize(a_written.countRegion + 1);
			auto& row = pending[a_written.countRegion];
			if (row) {
				row->read = a_written.lastCounts != nullptr;
				if (row->read)
					row->words = *a_written.lastCounts;
				CullHistory::NoteCounters(*row);
				if (row->read)
					NoteFoliageCheck(row->words);
			}
			row.emplace();
			row->renderFrame = globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0;
			row->sceneStep = Scene::FrameView::Get().SceneStep();
			row->stamp = a_written.latch.visibilityStamp;
			row->inputs = a_written.latch.drawCount;
		}
	}

	void NoteCullLatch(const CullLatchWritten& a_written)
	{
		DrawsState::Get().colourLatch = a_written.latch;
		auto& counters = State();
		counters.colourRegion = a_written.countRegion;
		if (a_written.countRegion == org::RunReadback::kNoRegion)
			return;
		NoteHistory(counters, a_written);
		auto& sample = counters.sample;
		if (!sample || sample->read || sample->region != a_written.countRegion)
			return;
		if (a_written.lastCounts) {
			sample->words = *a_written.lastCounts;
			sample->read = true;
		} else
			sample.reset();
	}

	void ReadCullCounters(const MainEpochDone& a_epoch)
	{
		if (a_epoch.depthOnly)
			return;
		auto& a_stats = a_epoch.stats;
		auto& counters = State();
		const std::uint32_t region = std::exchange(counters.colourRegion, org::RunReadback::kNoRegion);
		if (auto& sample = counters.sample; sample && sample->read) {
			const auto& words = sample->words;
			a_stats.cullDrawn = words[kCountDrawnWord];
			a_stats.cullRejected = words[kCountCulledWord];
			a_stats.cullTested = words[kCountTestedWord];
			a_stats.cullOccluded = words[kCountOccludedWord];
			a_stats.cullDrawnPhaseTwo = words[kCountDrawnPhaseTwoWord];
			a_stats.cullRetests = words[kCountRetestsWord];
			a_stats.foliageNumbers = words[kCountFoliageNumbersWord];
			a_stats.foliagePoseGroups = words[kCountFoliagePoseGroupsWord];
			a_stats.foliageRaster = words[kCountFoliageRasterWord];
			a_stats.foliagePixels = words[kCountFoliagePixelsWord];
			a_stats.foliageBadIds = words[kCountFoliageBadIdsWord];
			std::copy_n(words.begin() + kCountFoliageBadIdWord, a_stats.foliageBadId.size(), a_stats.foliageBadId.begin());
			a_stats.foliageUnlit = words[kCountFoliageUnlitWord];
			a_stats.unplannedDraws = words[kCountUnplannedWord];
			a_stats.bucketOverflow = words[kCountBucketOverflowWord];
			a_stats.deferredDropped = words[kCountDeferredDroppedWord];
			sample.reset();
			return;
		}
		// This also replaces a sample whose region was not committed again, as after a graph build.
		if ((counters.epochs++ % 120) != 0 || region == org::RunReadback::kNoRegion)
			return;
		counters.sample.emplace().region = region;
	}
}
