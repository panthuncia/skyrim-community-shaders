// The mailbox whose values hold changes: one that nobody took goes in front of the next, and one that was taken is not joined again.
#include "RenderGraph/Async/LatestSlot.h"

#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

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

	using Steps = std::vector<int>;
	constexpr auto kInFront = [](const Steps& a_older, Steps& a_newer) { a_newer.insert(a_newer.begin(), a_older.begin(), a_older.end()); };
	using JoinedSlot = RenderGraph::Frame::LatestSlot<Steps, RenderGraph::Frame::Joined<kInFront>>;
	using WholeSlot = RenderGraph::Frame::LatestSlot<Steps, RenderGraph::Frame::WholeValue>;

	std::unique_ptr<Steps> Of(int a_step) { return std::make_unique<Steps>(Steps{ a_step }); }

	void Joins()
	{
		JoinedSlot slot;
		slot.Post(Of(1));
		slot.Post(Of(2));
		slot.Post(Of(3));
		const auto all = slot.Take();
		Check(all && *all == Steps{ 1, 2, 3 }, "values nobody took join, older before newer");
		Check(!slot.Take(), "a take empties the slot");
		slot.Post(Of(4));
		Steps held{ 0 };
		Check(slot.TakeInto(held) && held == Steps{ 4 }, "after a take the next value stands alone");
		Check(!slot.TakeInto(held) && held == Steps{ 4 }, "an empty slot leaves the held value");
	}

	void Replaces()
	{
		WholeSlot slot;
		slot.Post(Of(1));
		slot.Post(Of(2));
		const auto newest = slot.Take();
		Check(newest && *newest == Steps{ 2 }, "a whole value replaces the one before");
	}

	void Threads()
	{
		constexpr int kCount = 20000;
		JoinedSlot slot;
		std::thread poster([&] {
			for (int step = 0; step < kCount; ++step)
				slot.Post(Of(step));
		});
		Steps seen;
		while (seen.size() < kCount)
			if (const auto some = slot.Take())
				seen.insert(seen.end(), some->begin(), some->end());
		poster.join();
		bool inOrder = seen.size() == kCount;
		for (int step = 0; inOrder && step < kCount; ++step)
			inOrder = seen[step] == step;
		Check(inOrder, "a consumer beside the poster gets every step once, in order");
	}
}

int main()
{
	Joins();
	Replaces();
	Threads();
	if (!failures)
		std::printf("all passed\n");
	return failures ? 1 : 0;
}
