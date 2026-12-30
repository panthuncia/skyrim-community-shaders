// A snapshot nobody adopted hands its events on to the next one: none is lost, and folding step by step gives what folding at once gives.
#include "Check.h"
#include "Snapshot/Events.h"

using Snapshot::Events;

namespace
{
	Events Make(bool a_breaks, std::uint32_t a_updates, float a_delta, std::uint64_t a_serial, std::uint32_t a_width)
	{
		return { .breaksHistory = a_breaks, .gameUpdates = a_updates, .gameDelta = a_delta, .windowSize = { a_serial, a_width, a_width / 2 } };
	}

	bool Same(const Events& a, const Events& b)
	{
		return a.breaksHistory == b.breaksHistory && a.gameUpdates == b.gameUpdates && a.gameDelta == b.gameDelta && a.windowSize.serial == b.windowSize.serial &&
		       a.windowSize.width == b.windowSize.width && a.windowSize.height == b.windowSize.height;
	}

	void BreaksJoinAndCountsAdd()
	{
		for (const bool older : { false, true })
			for (const bool newer : { false, true }) {
				auto events = Make(newer, 1, 0.25f, 0, 0);
				events.MergeOlder(Make(older, 2, 0.5f, 0, 0));
				Check(events.breaksHistory == (older || newer), "a break on either side is there, and none that neither had");
				Check(events.gameUpdates == 3, "the game updates add");
				Check(events.gameDelta == 0.75f, "the game time adds");
			}
	}

	void TheNewerSizeWins()
	{
		auto newer = Make(false, 1, 0.0f, 5, 1920);
		newer.MergeOlder(Make(false, 1, 0.0f, 4, 1280));
		Check(newer.windowSize.serial == 5 && newer.windowSize.width == 1920 && newer.windowSize.height == 960, "an older request does not replace a newer one");

		auto without = Make(false, 1, 0.0f, 0, 0);
		without.MergeOlder(Make(false, 1, 0.0f, 4, 1280));
		Check(without.windowSize.serial == 4 && without.windowSize.width == 1280 && without.windowSize.height == 640, "a request the newer snapshot lacks is kept, whole");
	}

	void ThreeInARow()
	{
		const auto first = Make(true, 1, 0.5f, 3, 800);
		const auto second = Make(false, 0, 0.0f, 7, 1600);
		const auto third = Make(false, 1, 0.25f, 7, 1600);

		// Each replaced before adoption: the first folds into the second, and that into the third.
		auto folded = second;
		folded.MergeOlder(first);
		auto stepwise = third;
		stepwise.MergeOlder(folded);

		auto direct = third;
		direct.MergeOlder(second);
		direct.MergeOlder(first);
		Check(Same(stepwise, direct), "two steps give what one gives");
		Check(stepwise.gameUpdates == 2 && stepwise.gameDelta == 0.75f && stepwise.windowSize.serial == 7, "nothing is counted twice");
		Check(stepwise.breaksHistory, "the oldest snapshot's break is still there");
	}
}

int main()
{
	BreaksJoinAndCountsAdd();
	TheNewerSizeWins();
	ThreeInARow();
	return failures ? 1 : 0;
}
