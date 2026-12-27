// Which description a stage's frame slots take when a row follows the frame's parity (SlotDescriptions).

#include "RenderGraph/Frame/SlotParity.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace
{
	constexpr std::uint32_t kSlots = 4;

	void Require(bool a_condition, const char* a_what)
	{
		if (a_condition)
			return;
		std::fprintf(stderr, "SlotParityTests: %s\n", a_what);
		std::exit(1);
	}

	/** @brief A stage with one row for each parity, and a setting both share. */
	struct Fields
	{
		std::uint32_t setting = 0;
		std::uint32_t row = 0;
		bool operator==(const Fields&) const = default;
	};
}

int main()
{
	using namespace RenderGraph::Frame;

	for (std::uint64_t frame = 1; frame < 64; ++frame)
		Require(ParityOfSlot(static_cast<std::uint32_t>(frame % kSlots)) == (frame & 1u), "a slot has the parity of its frames");

	{
		std::array<int, 2> calls{};
		const auto describe = [&](std::uint32_t a_parity) {
			++calls[a_parity];
			return Fields{ 7, 1u << a_parity };
		};
		SlotDescriptions<Fields, decltype(describe)> described(describe);
		described.Set(1, { 7, 2 });
		Require(described.Of(1).row == 2 && described.Of(3).row == 2 && calls[0] == 0 && calls[1] == 0, "a description given is not made again");
		Require(described.Of(0).row == 1 && described.Of(2).row == 1 && calls[0] == 1, "the other parity is described once, when asked for");
	}

	// A switch hands every slot its own description, so a steady scene switches nothing after it.
	std::array<Fields, kSlots> schedule{};
	for (std::uint64_t frame = 1; frame < 40; ++frame) {
		const auto slot = static_cast<std::uint32_t>(frame % kSlots);
		const std::uint32_t setting = frame < 21 ? 1 : 2;
		const auto describe = [&](std::uint32_t a_parity) { return Fields{ setting, 1u << a_parity }; };
		SlotDescriptions<Fields, decltype(describe)> described(describe);
		const bool switches = !(schedule[slot] == described.Of(slot));
		if (switches)
			for (std::uint32_t s = 0; s < kSlots; ++s)
				schedule[s] = described.Of(s);
		Require(switches == (frame == 1 || frame == 21), "only a changed setting switches the slots");
		Require(schedule[slot].row == 1u << (frame & 1u), "a frame runs with the row of its parity");
	}
	return 0;
}
