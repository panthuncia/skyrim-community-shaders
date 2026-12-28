// The hand-over of three slots: what a take returns, what a refused one leaves, and that no slot is ever read while it is written.
#include "RenderGraph/Async/TripleSlots.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <thread>

using RenderGraph::Frame::TripleSlots;
using Taken = TripleSlots::Taken;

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

	void TakesTheNewest()
	{
		TripleSlots handover;
		std::array<int, 3> values{};
		const auto write = [&](int a_value) {
			values[handover.WriteSlot()] = a_value;
			handover.Publish();
		};
		Check(handover.Take() == Taken::Nothing, "nothing to take before the first value");
		write(1);
		write(2);
		Check(handover.Take() == Taken::Newest && values[handover.ReadSlot()] == 2, "a take skips the replaced value");
		Check(handover.Take() == Taken::Nothing && values[handover.ReadSlot()] == 2, "a second take keeps the value");
		write(3);
		write(4);
		write(5);
		Check(values[handover.ReadSlot()] == 2, "the writer leaves the reader's slot alone");
		Check(handover.Take() == Taken::Newest && values[handover.ReadSlot()] == 5, "the next take has the newest again");
	}

	void RefusesByTheNote()
	{
		TripleSlots handover;
		std::array<std::uint32_t, 3> values{};
		const auto write = [&](std::uint32_t a_size) {
			values[handover.WriteSlot()] = a_size;
			handover.Publish(a_size);
		};
		const auto take = [&](std::uint32_t a_room) { return handover.TakeIf([&](std::uint32_t a_size) { return a_size <= a_room; }); };
		write(4);
		Check(take(4) == Taken::Newest, "a value that fits is taken");
		write(9);
		Check(take(4) == Taken::Refused && values[handover.ReadSlot()] == 4, "a refused take keeps the old value");
		Check(take(9) == Taken::Newest && values[handover.ReadSlot()] == 9, "the refused value is still there");
	}

	// Each value fills its slot with one number, so a slot read while it is written shows two.
	void TwoThreads()
	{
		constexpr std::uint32_t kValues = 200000;
		struct Slot
		{
			std::array<std::uint32_t, 16> words{};
		};
		TripleSlots handover;
		std::array<Slot, 3> slots;
		std::thread writer([&] {
			for (std::uint32_t value = 1; value <= kValues; ++value) {
				slots[handover.WriteSlot()].words.fill(value);
				handover.Publish(value);
			}
		});
		std::uint32_t last = 0;
		bool whole = true, forward = true;
		while (last < kValues) {
			std::uint32_t note = 0;
			const bool even = (last & 1) == 0;
			const auto taken = even ? handover.Take() : handover.TakeIf([&](std::uint32_t a_note) { note = a_note; return true; });
			if (taken != Taken::Newest)
				continue;
			const auto& words = slots[handover.ReadSlot()].words;
			for (const auto word : words)
				whole = whole && word == words[0];
			forward = forward && words[0] > last && (even || words[0] == note);
			last = words[0];
			if (!whole || !forward)
				break;
		}
		writer.join();
		Check(whole, "a slot is read whole");
		Check(forward, "values come in order, each with its own note");
	}
}

int main()
{
	TakesTheNewest();
	RefusesByTheNote();
	TwoThreads();
	if (!failures)
		std::printf("TripleSlotsTests: passed\n");
	return failures ? 1 : 0;
}
