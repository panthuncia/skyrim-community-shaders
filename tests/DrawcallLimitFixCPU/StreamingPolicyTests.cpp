// The texture streaming policy's pure functions (src/TextureStreaming/Policy.h) over a small controller: ticks, window builds that
// land late, and a holder that pins.

#undef NDEBUG
#include "TextureStreaming/Policy.h"
#include "TextureStreaming/UpgradeQueue.h"

#include <cassert>
#include <cmath>
#include <deque>

namespace
{
	using namespace TextureStreaming::Policy;

	constexpr std::uint32_t kBase = 5;

	struct Texture
	{
		std::uint32_t resident = kNoWindow;
		std::uint32_t demand = kBase;
		bool pinned = false;
		Pace pace;
		std::deque<std::uint32_t> builds;  // asked for, not there yet

		void Land()
		{
			if (builds.empty())
				return;
			const auto top = builds.front();
			builds.pop_front();
			if (Shows(pinned, resident, top))
				resident = top;
		}
		void Tick()
		{
			const std::uint32_t wanted = pinned ? 0 : demand;
			if (builds.empty() && Decide(resident, wanted, pace) != Action::None)
				builds.push_back(wanted);
		}
		// Whether the holder can draw.
		bool Pin()
		{
			pinned = true;
			if (resident == 0)
				return true;
			builds.push_back(0);
			return false;
		}
	};

	// A full window nobody on screen wants goes back to the base, unless it is pinned.
	void UnwantedWindowShrinks()
	{
		Texture texture{ .resident = 0 };
		for (std::uint32_t tick = 0; tick < 2 * kDowngradeTicks; ++tick, texture.Land())
			texture.Tick();
		assert(texture.resident == kBase);
	}

	// A pin holds whatever was resident and whatever was on its way when it was made: once its holder can draw, it always can.
	void PinHolds()
	{
		for (std::uint32_t resident = 0; resident <= kBase; ++resident)
			for (std::uint32_t before = 0; before < 2 * kDowngradeTicks; ++before) {
				Texture texture{ .resident = resident };
				for (std::uint32_t tick = 0; tick < before; ++tick) {
					texture.Land();
					texture.Tick();
				}
				bool drew = texture.Pin();
				for (std::uint32_t tick = 0; tick < 3 * kDowngradeTicks; ++tick) {
					texture.Tick();
					texture.Land();
					const bool draws = texture.resident == 0;
					assert(draws || !drew);
					drew = draws;
				}
				assert(drew);
			}
	}

	// The first window is shown whatever its size, or a pinned texture would have none at all.
	void FirstWindowShows()
	{
		assert(Shows(true, kNoWindow, kBase));
		assert(Shows(true, kBase, 0));
		assert(!Shows(true, 0, kBase));
		assert(Shows(false, 0, kBase));
	}

	// The windows take what is left under the aim, keep a tenth of the budget when nothing is, and never pass the highest share or the cap.
	void AllowanceKeepsToTheTarget()
	{
		Room room{ .budget = 1000, .aim = 780, .highest = 920 };
		assert(Allowance(room, 500) == 280);
		assert(Allowance(room, 700) == 100);
		assert(Allowance(room, 800) == 100);
		assert(Allowance(room, 860) == 60);
		assert(Allowance(room, 950) == 0);
		room.cap = 600;
		assert(Allowance(room, 500) == 100);
		assert(Allowance(room, 400) == 200);
		assert(Allowance(room, 620) == 0);
		room.cap = 5000;
		assert(Allowance(room, 500) == 280);
	}

	void BaseKeepsBothSidesPresent()
	{
		assert(BaseTop(2048, 2048, 12, 128) == 4);
		assert(BaseTop(1024, 256, 11, 128) == 2);  // 256x64, not 128x32
		assert(BaseTop(256, 1024, 11, 64) == 2);
		assert(BaseTop(1024, 32, 11, 128) == 3);    // absent at any size
		assert(BaseTop(1000, 1000, 10, 128) == 1);  // 250 is not whole blocks
	}

	void InsideIsNotNear()
	{
		assert(InsideSphere(11999.0f, 12000.0f));
		assert(!InsideSphere(12001.0f, 12000.0f));
	}

	// Grass's floor: at 1440p a large texture keeps about a plant's height in texels, and feedback may ask for more.
	void GrassFloorIsModest()
	{
		constexpr float k = 1300.0f;
		const float floor = FootprintAtRadii(4.0f, k, 1.0f);
		assert(TopForFootprint(8192, floor, 6) == 3);
		assert(TopForFootprint(4096, floor, 5) == 2);
		assert(TopForFootprint(256, floor, 1) == 0);
		assert(FootprintAtRadii(1.0f, k, 1.0f) < floor);
	}

	// A build that ends starts the next upgrade, in order, and the tick hears of it.
	void UpgradesFollowEachOther()
	{
		TextureStreaming::UpgradeQueue queue(2);
		const auto first = queue.Offer({ { 1, 0 }, { 2, 1 }, { 3, 2 }, { 4, 3 } });
		assert(first.size() == 2 && first[0].texture == 1 && first[1].texture == 2);
		assert(!queue.Finished(9));  // a base window's build frees no place
		const auto next = queue.Finished(2);
		assert(next && next->texture == 3 && next->top == 2);
		assert(!queue.Finished(2));
		// The tick takes back what waits, and what still runs keeps its place.
		const auto started = queue.Recall();
		assert(started.size() == 1 && started[0].texture == 3);
		assert(!queue.Finished(1));
		assert(queue.Offer({ { 4, 3 }, { 5, 0 } }).size() == 1);
		// A lost build gives its place up at the next offer.
		queue.Recall();
		queue.Forget(3);
		const auto last = queue.Offer({ { 5, 0 }, { 6, 0 } });
		assert(last.size() == 1 && last[0].texture == 5);
	}

	// A file that can't be read is given up, a window there was no room for never is. Either way nobody waits for it forever.
	void LackOfRoomIsNotGivenUp()
	{
		FailedLoads window;
		for (std::uint32_t i = 1; i <= kMaxLoadTries * 3; ++i) {
			assert(window.Add(LoadFailure::Window) == i);
			assert(!window.GaveUp() && window.StopWaiting() == (i >= kMaxLoadTries));
		}
		// One that is shown ends the row.
		assert(window.End() && !window.Count() && !window.StopWaiting() && !window.End());
		FailedLoads file;
		file.Add(LoadFailure::Window);
		for (std::uint32_t i = 1; i <= kMaxLoadTries; ++i) {
			assert(!file.GaveUp());
			file.Add(LoadFailure::File);
		}
		assert(file.GaveUp() && file.StopWaiting());
		// It is still tried, each wait twice the last up to the longest. The try that works ends the row.
		std::uint32_t wait = file.BrokenWait();
		assert(wait == kBrokenAskAgainTicks);
		for (std::uint32_t i = 1; i <= kBrokenDoublings; ++i) {
			file.Add(LoadFailure::File);
			assert(file.BrokenWait() == wait * 2);
			wait = file.BrokenWait();
		}
		file.Add(LoadFailure::File);
		assert(file.BrokenWait() == wait);
		assert(file.End() && !file.GaveUp());
	}
}

int main()
{
	LackOfRoomIsNotGivenUp();
	UpgradesFollowEachOther();
	GrassFloorIsModest();
	BaseKeepsBothSidesPresent();
	InsideIsNotNear();
	AllowanceKeepsToTheTarget();
	UnwantedWindowShrinks();
	PinHolds();
	FirstWindowShows();
	return 0;
}
