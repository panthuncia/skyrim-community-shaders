// A snapshot nobody adopted hands its events on to the next one: none is lost, and folding step by step gives what folding at once gives.
#include "Snapshot/Events.h"

#include <cstdio>

using Snapshot::Event;
using Snapshot::Events;

namespace
{
	int failures = 0;
	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAILED: %s\n", a_what);
			++failures;
		}
	}

	Events Make(Event a_flags, std::uint32_t a_updates, float a_delta, std::uint64_t a_serial, std::uint32_t a_width)
	{
		Events events;
		events.Add(a_flags);
		events.gameUpdates = a_updates;
		events.gameDelta = a_delta;
		events.windowSize = { a_serial, a_width, a_width / 2 };
		return events;
	}

	bool Same(const Events& a, const Events& b)
	{
		return a.flags == b.flags && a.gameUpdates == b.gameUpdates && a.gameDelta == b.gameDelta && a.windowSize.serial == b.windowSize.serial &&
		       a.windowSize.width == b.windowSize.width && a.windowSize.height == b.windowSize.height;
	}

	void FlagsJoinAndCountsAdd()
	{
		auto newer = Make(Event::Teleport, 1, 0.25f, 0, 0);
		newer.MergeOlder(Make(Event::CameraCut | Event::LoadStarted, 2, 0.5f, 0, 0));
		Check(newer.Has(Event::Teleport) && newer.Has(Event::CameraCut) && newer.Has(Event::LoadStarted), "each side's events are there");
		Check(!newer.Has(Event::FirstAfterLoad), "no event that neither had");
		Check(newer.gameUpdates == 3, "the game updates add");
		Check(newer.gameDelta == 0.75f, "the game time adds");
	}

	void TheNewerSizeWins()
	{
		auto newer = Make(Event::None, 1, 0.0f, 5, 1920);
		newer.MergeOlder(Make(Event::None, 1, 0.0f, 4, 1280));
		Check(newer.windowSize.serial == 5 && newer.windowSize.width == 1920 && newer.windowSize.height == 960, "an older request does not replace a newer one");

		auto without = Make(Event::None, 1, 0.0f, 0, 0);
		without.MergeOlder(Make(Event::None, 1, 0.0f, 4, 1280));
		Check(without.windowSize.serial == 4 && without.windowSize.width == 1280 && without.windowSize.height == 640, "a request the newer snapshot lacks is kept, whole");
	}

	void ThreeInARow()
	{
		const auto first = Make(Event::LoadStarted, 1, 0.5f, 3, 800);
		const auto second = Make(Event::FirstAfterLoad, 0, 0.0f, 7, 1600);
		const auto third = Make(Event::CameraCut, 1, 0.25f, 7, 1600);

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
		Check(stepwise.Has(Event::LoadStarted) && stepwise.Has(Event::FirstAfterLoad) && stepwise.Has(Event::CameraCut), "the oldest snapshot's event is still there");
	}
}

int main()
{
	FlagsJoinAndCountsAdd();
	TheNewerSizeWins();
	ThreeInARow();
	if (!failures)
		std::printf("all passed\n");
	return failures ? 1 : 0;
}
