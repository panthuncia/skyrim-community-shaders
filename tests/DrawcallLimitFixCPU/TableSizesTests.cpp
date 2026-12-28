// How the largest tables grow and shrink: a new size leaves room before the next change in either direction, a table never gets smaller
// without its owner's event, and one that has no room for a second version stays as it is.

#include "SceneRenderer/Render/Resources/IndexRanges.h"
#include "SceneRenderer/Render/Resources/TableSizes.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace
{
	using namespace SceneRenderer::Draws;
	using namespace SceneRenderer::Draws::TableSizes;

	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "TableSizesTests: %s\n", a_what);
		std::abort();
	}

	void Sizes()
	{
		for (const Rule& rule : { kIndexPool, kGrassInstances, kPosedFoliage }) {
			for (std::uint64_t need = 4096; need < (1ull << 32); need = need * 3 + 1) {
				const auto held = rule.Fresh(need);
				Require(held >= need, "a new table holds its need");
				Require(!rule.Low(held, need), "a new table is not at once too large");
				const auto low = held / 100 * rule.shrinkAtPercent;
				Require(rule.Low(held, low), "a table is too large at its line");
				Require(rule.Fresh(low) < held, "a shrink makes the table smaller");
				Require(!rule.Low(rule.Fresh(low), low), "a shrunk table does not shrink again for the same need");
			}
			Require(!rule.Low(rule.least, 0), "a table at its least size stays");
		}
	}

	// The need has the slack for fragmentation already.
	void IndexPoolSizes()
	{
		constexpr std::uint64_t live = 60'000'000;
		const auto held = kIndexPool.Fresh(PoolSlack(live));
		Require(held <= live * 127 / 100, "a new pool is about a quarter larger than what it holds");
		Require(PoolSlack(live * 111 / 100) <= held, "a pool holds a tenth more indices without growing");
		Require(!kIndexPool.Low(held, PoolSlack(live * 80 / 100)), "a pool keeps its size when a fifth of its indices leave");
		Require(kIndexPool.Low(held, PoolSlack(live * 70 / 100)), "a pool is too large when three tenths leave");
	}

	void Asks()
	{
		Require(Ask(1000, 400, false) == 1000, "without permission the table keeps its size");
		Require(Ask(1000, 1400, false) == 1400, "growth needs no permission");
		Require(Ask(1000, 400, true) == 400, "with permission the need is asked for");
		Require(Fits(60, 100, 40), "what just fits fits");
		Require(!Fits(60, 100, 41), "one byte more does not");
		Require(!Fits(101, 100, 0), "nothing fits past the limit");
	}

	void PaidShrinks()
	{
		constexpr std::uint64_t held = 10'000, need = 6'000, live = 5'000;
		Turnover turnover;
		Require(!turnover.Due(kIndexPool, held, need, live, 9'000), "the first look at a capacity only starts the count");
		Require(!turnover.Due(kIndexPool, held, need, live, 2'499), "less than half of the copy arrived");
		Require(turnover.Due(kIndexPool, held, need, live, 1), "half of the copy arrived");
		Require(turnover.Due(kIndexPool, held, need, live, 0), "a shrink that had to wait stays due");
		Require(!turnover.Due(kIndexPool, held, 9'000, live, 5'000), "a need that came back ends it");
		Require(!turnover.Due(kIndexPool, held, need, live, 2'499), "and the count starts again");
		Require(!turnover.Due(kIndexPool, held + 1, need, live, 5'000), "a new capacity starts the count again");
	}

	void PoseSizes()
	{
		constexpr std::uint32_t most = 32'768;
		Require(PoseGroupsFor(0, most) == kPoseGroupStep, "no foliage keeps one step");
		Require(PoseGroupsFor(1'638, most) == 2'048 && PoseGroupsFor(1'640, most) == 4'096, "a quarter more, in steps");
		Require(PoseGroupsFor(30'000, most) == most && PoseGroupsFor(~0u, most) == most, "never past the most");
		Require(PoseGroupsFor(500, 1'000) == 1'000, "nor when the most is below a step");
	}

	void PoseDemands()
	{
		constexpr std::uint32_t most = 32'768;
		const auto fits = [](std::uint32_t) { return true; };
		const auto full = [](std::uint32_t) { return false; };
		PoseDemand demand;
		Require(!demand.Note(100, 0, most, fits), "a small demand moves nothing");
		Require(!demand.Note(20'000, 0, most, fits) && !demand.Note(100, 0, most, fits), "one frame's spike moves nothing");
		Require(!demand.Note(5'000, 0, most, fits), "the first frame of a new demand waits for a second");
		Require(!demand.Note(5'000, 0, most, full) && demand.groups == kPoseGroupStep, "without room the size stays");
		Require(demand.Note(5'000, 0, most, fits) && demand.groups == 8'192, "the next frame asks again");
		Require(!demand.Note(7'000, 0, most, fits) && !demand.Note(7'000, 0, most, fits), "the room above the need is there to be used");
		Require(!demand.Note(0, 0, most, fits) && demand.groups == 8'192, "looking away keeps the size");
		Require(!demand.Note(0, 1, most, fits) && !demand.Note(0, 1, most, fits) && demand.groups == 8'192, "a load keeps what the last place used");
		Require(!demand.Note(100, 1, most, fits), "nothing shrinks between loads");
		Require(!demand.Note(0, 2, most, full) && !demand.Note(0, 2, most, full) && demand.groups == 8'192, "without room it does not shrink");
		Require(!demand.Note(5'000, 3, most, fits) && !demand.Note(5'000, 3, most, fits), "a new place that wants the size keeps it");
		Require(!demand.Note(0, 4, most, fits) && !demand.Note(0, 4, most, fits), "so does one after it");
		Require(!demand.Note(0, 5, most, fits) && demand.Note(0, 5, most, fits) && demand.groups == kPoseGroupStep, "the second place with little foliage shrinks");
		Require(!demand.Note(5'000, 6, most, fits) && demand.Note(5'000, 6, most, fits) && demand.groups == 8'192, "foliage again");
		Require(!demand.Note(0, 7, most, fits) && !demand.Note(0, 7, most, fits) && !demand.Note(0, 8, most, fits), "a load, and another");
		Require(!demand.Note(0, 8, most, full) && demand.Note(0, 8, most, fits) && demand.groups == kPoseGroupStep, "a shrink without room is asked for again");
	}
}

int main()
{
	Sizes();
	IndexPoolSizes();
	Asks();
	PaidShrinks();
	PoseSizes();
	PoseDemands();
	return 0;
}
