// The culling's counters, always on. Every colour execution's count words go to the cull history, and every 120th epoch's to the
// statistics. Under full statistics or set parity they are compared with the CPU's sun test. Set parity adds the terrain near test.

#include "CullHistory.h"
#include "DrawsState.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeScene.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "Snapshot/CopyGroup.h"
#include "State.h"
#include "Utils/Zones.h"

#include <Render/RunReadback.h>
#include <bit>

namespace DCLF::Diagnostics
{
	namespace
	{
		/**
		 * @brief The CPU's side of a sample, a copy group member (the collecting group's, or the next update's). It tests the bounds of the
		 * rows the GPU read. The render thread reads the results once `done` is set.
		 */
		struct CpuSide
		{
			decltype(KeptView<Draws::DrawInput>::elements) resident;  // immutable
			std::vector<Draws::DrawInput> inputs;                     // its input list, copied
			org::async::KeptElements<BindlessPlacement> rows;         // the frame's, as the GPU has them
			std::vector<Draws::GpuCascade> cascades;
			bool sunOn = false, terrain = false;
			float margin = 0.0f;
			std::array<float, 4> terrainNear{};
			std::uint32_t sunTested = 0, sunMissed = 0, sunBorderMissed = 0, sunBorderMet = 0, terrainTested = 0, terrainNearCount = 0;
			std::atomic<bool> done{ false };

			void Run()
			{
				DCLF_ZONE("CS.DCLF.CullCounters.CpuSide");
				const RE::NiPoint3 eye{ terrainNear[0], terrainNear[1], terrainNear[2] };
				const auto test = [&](const Draws::DrawInput& a_input) {
					// These conditions and their order match BuildDrawsCS.
					const bool sun = sunOn && (a_input.view.mask & Draws::kColourViewBits) && (a_input.flags & kObjectSunTest);
					const bool nearTest = terrain && (a_input.view.mask & Draws::kDepthViewBits) && ObjectTerrainGroup(a_input.flags) == 1;
					if ((!sun && !nearTest) || a_input.objectIndex >= rows->size())
						return;
					const auto& bound = (*rows)[a_input.objectIndex].bound;
					if (bound[3] < 0.0f)
						return;  // its ticket hides it, so the shader drops it first
					if (sun) {
						++sunTested;
						bool met = false, surely = false, border = false;
						for (const auto& cascade : cascades) {
							double slack = 0.0;
							const auto side = Draws::SunCascadeSide(cascade, bound, bound[3] + margin, slack);
							met |= slack >= 0.0;
							surely |= side == Draws::CascadeSide::In;
							border |= side == Draws::CascadeSide::Border;
						}
						sunMissed += met ? 0 : 1;
						if (border && !surely)
							++(met ? sunBorderMet : sunBorderMissed);
					}
					if (nearTest) {
						++terrainTested;
						terrainNearCount += RE::NiPoint3{ bound[0], bound[1], bound[2] }.GetDistance(eye) - bound[3] <= terrainNear[3] ? 1 : 0;
					}
				};
				if (resident)
					for (const auto& input : *resident)
						test(input);
				for (const auto& input : inputs)
					test(input);
				rows = {};
				resident.reset();
				inputs = {};
				done.store(true, std::memory_order_release);
			}
		};

		/** @brief A colour sample, armed after its epoch. Its words come with its region's next colour commit. */
		struct ColourSample
		{
			std::uint32_t region = 0;
			std::shared_ptr<CpuSide> cpu;
			bool terrainCpu = false;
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
		auto& state = DrawsState::Get();
		if (a_written.depthOnly) {
			std::copy(std::begin(a_written.latch.terrainNear), std::end(a_written.latch.terrainNear), state.terrainNearUpload.begin());
			return;
		}
		state.sunUpload = a_written.latch;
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
		const MainPayload& a_payload = a_epoch.payload;
		const auto& impl = DrawsView::Get();
		auto& counters = State();
		const std::uint32_t region = std::exchange(counters.colourRegion, org::RunReadback::kNoRegion);
		if (auto& sample = counters.sample; sample && sample->read) {
			if (sample->cpu && !sample->cpu->done.load(std::memory_order_acquire))
				return;
			const auto& words = sample->words;
			a_stats.cullDrawn = words[kCountDrawnWord];
			a_stats.cullRejected = words[kCountCulledWord];
			a_stats.cullTested = words[kCountTestedWord];
			a_stats.cullOccluded = words[kCountOccludedWord];
			a_stats.hzbNear = words[kCountHzbNearWord];
			a_stats.hzbFar = words[kCountHzbFarWord];
			a_stats.hzbSampled = words[kCountHzbSampledWord];
			auto& hzb = a_stats.hzbSample;
			hzb.valid = words[kSampleTakenWord] != 0;
			if (hzb.valid) {
				hzb.farthest = std::bit_cast<float>(words[kSampleFarthestWord]);
				hzb.nearestZ = std::bit_cast<float>(words[kSampleNearestZWord]);
				hzb.uvMin[0] = (words[kSampleUvMinWord] & 0xFFFF) / 65535.0f;
				hzb.uvMin[1] = (words[kSampleUvMinWord] >> 16) / 65535.0f;
				hzb.uvMax[0] = (words[kSampleUvMaxWord] & 0xFFFF) / 65535.0f;
				hzb.uvMax[1] = (words[kSampleUvMaxWord] >> 16) / 65535.0f;
				hzb.mip = words[kSampleMipWord];
			}
			a_stats.cullDrawnPhaseTwo = words[kCountDrawnPhaseTwoWord];
			a_stats.cullRescuedByPhaseTwo = words[kCountRescuedByPhaseTwoWord];
			a_stats.cullRetests = words[kCountRetestsWord];
			a_stats.foliageNumbers = words[kCountFoliageNumbersWord];
			a_stats.foliagePoseGroups = words[kCountFoliagePoseGroupsWord];
			a_stats.foliageRaster = words[kCountFoliageRasterWord];
			a_stats.foliagePixels = words[kCountFoliagePixelsWord];
			a_stats.foliageBadIds = words[kCountFoliageBadIdsWord];
			std::copy_n(words.begin() + kCountFoliageBadIdWord, a_stats.foliageBadId.size(), a_stats.foliageBadId.begin());
			a_stats.foliageUnlit = words[kCountFoliageUnlitWord];
			a_stats.decalsCulled = words[kCountDecalsCulledWord];
			a_stats.decalsTested = words[kCountDecalsTestedWord];
			a_stats.sunTested = words[kCountSunTestedWord];
			a_stats.sunMissed = words[kCountSunMissedWord];
			a_stats.fadeTested = words[kCountFadeTestedWord];
			a_stats.fadeHidden = words[kCountFadeHiddenWord];
			if (impl.scene) {
				if (const auto* fades = Features::Fades::SceneOf(*impl.scene))
					a_stats.fadeRoots = fades->fadeRootCount;
			}
			a_stats.sunCpu = sample->cpu != nullptr;
			if (const auto& cpu = sample->cpu) {
				a_stats.sunCpuTested = cpu->sunTested;
				a_stats.sunCpuMissed = cpu->sunMissed;
				a_stats.sunBorderMissed = cpu->sunBorderMissed;
				a_stats.sunBorderMet = cpu->sunBorderMet;
				a_stats.terrainCpuTested = cpu->terrainTested;
				a_stats.terrainCpuNear = cpu->terrainNearCount;
			}
			a_stats.terrainNearTested = words[kCountTerrainNearTestedWord];
			a_stats.terrainNear = words[kCountTerrainNearWord];
			a_stats.terrainCpu = sample->terrainCpu;
			a_stats.unplannedDraws = words[kCountUnplannedWord];
			a_stats.bucketOverflow = words[kCountBucketOverflowWord];
			a_stats.deferredTested = words[kCountDeferredTestedWord];
			a_stats.deferredInView = words[kCountDeferredInViewWord];
			a_stats.deferredOccluded = words[kCountDeferredOccludedWord];
			a_stats.deferredDropped = words[kCountDeferredDroppedWord];
			sample.reset();
			return;
		}
		// This also replaces a sample whose region was not committed again, as after a graph build.
		if ((counters.epochs++ % 120) != 0 || region == org::RunReadback::kNoRegion)
			return;
		// The CPU's side costs a job over every resident, so it runs only where its result is read.
		const bool compare = Reports::FullStatistics() || Diagnostics::Observe().parity;
		const auto rows = compare ? FrameValues::Get().SharedRowsIfDone() : org::async::KeptElements<BindlessPlacement>{};
		if (compare && !rows)
			return;
		auto& sample = counters.sample.emplace();
		sample.region = region;
		if (!compare)
			return;
		const auto& terrainNearUpload = DrawsState::Get().terrainNearUpload;
		sample.terrainCpu = Diagnostics::Observe().parity && terrainNearUpload[3] > 0.0f;
		auto cpu = std::make_shared<CpuSide>();
		cpu->resident = a_payload.resident.elements;
		cpu->inputs = a_payload.body->inputList;
		cpu->rows = rows;
		cpu->cascades = impl.sunCascades;
		cpu->margin = DrawsState::Get().sunUpload.cullEye[3];
		cpu->sunOn = (DrawsState::Get().sunUpload.sunState & kSunTestOn) != 0;
		cpu->terrain = sample.terrainCpu;
		cpu->terrainNear = terrainNearUpload;
		sample.cpu = cpu;
		Snapshot::CopyGroup::Submit("DCLF cull counters", [cpu = std::move(cpu)] { cpu->Run(); });
	}
}
