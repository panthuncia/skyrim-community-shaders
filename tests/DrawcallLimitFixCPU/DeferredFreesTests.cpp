// Blocks dropped while background readers may hold them: none is freed under a reader, and none is left once the readers are done.
#include "EngineFixes/DeferredFrees.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

namespace
{
	std::atomic<int> failures = 0;
	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAILED: %s\n", a_what);
			++failures;
		}
	}

	constexpr std::uint32_t kAlive = 0xA11FE;
	constexpr std::uint32_t kFreed = 0xDEAD;

	// A "free" only marks the block, so a reader that comes too late reads the mark and not memory of somebody else.
	struct Block
	{
		std::atomic<std::uint32_t> state{ kAlive };
	};

	struct Entry
	{
		Entry* next = nullptr;
		std::uint64_t stamp = 0;
		Block* block = nullptr;
	};

	using Epochs = EngineFixes::ReaderEpochs;
	using Frees = EngineFixes::DeferredFrees<Entry>;

	std::unique_ptr<Entry> Of(Block& a_block, std::uint64_t a_stamp) { return std::make_unique<Entry>(Entry{ nullptr, a_stamp, &a_block }); }
	void Free(Entry& a_entry) { a_entry.block->state.store(kFreed, std::memory_order_relaxed); }

	void WaitsForTheRun()
	{
		Epochs epochs;
		Frees frees;
		std::array<Block, 2> blocks;
		const int reader = epochs.Claim();
		Check(!epochs.Covered(epochs.Stamp()), "no run, nothing to wait for");

		Check(epochs.Begin(reader), "the outer run begins");
		Check(!epochs.Begin(reader), "a run inside it is not a run of its own");
		const auto during = epochs.Stamp();
		Check(epochs.Covered(during), "a run that began before the drop covers it");
		frees.Push(Of(blocks[0], during));
		frees.Drain(epochs, Free);
		Check(blocks[0].state == kAlive, "the block stays while the run goes on");

		epochs.End(reader);
		Check(epochs.Begin(reader), "the next run begins");
		Check(!epochs.Covered(during), "a later run does not cover an earlier drop");
		frees.Push(Of(blocks[1], epochs.Stamp()));
		frees.Drain(epochs, Free);
		Check(blocks[0].state == kFreed, "the first block goes once its run is over");
		Check(blocks[1].state == kAlive, "the second waits for the run that covers it");
		epochs.End(reader);
		frees.Drain(epochs, Free);
		Check(blocks[1].state == kFreed, "and goes after it");
	}

	void SlotsRunOut()
	{
		Epochs epochs;
		for (std::size_t i = 0; i < Epochs::kSlots; ++i)
			Check(epochs.Claim() == static_cast<int>(i), "each thread gets its own slot");
		Check(epochs.Claim() == -1, "no slot is given twice");
	}

	void Threads()
	{
		constexpr int kReaders = 2, kDroppers = 2, kDrops = 20000;
		Epochs epochs;
		Frees frees;
		// Every block there will be, so a late read stays inside memory the test owns.
		std::vector<Block> blocks(kDroppers * (kDrops + 1));
		std::array<std::atomic<Block*>, kDroppers> linked{};
		for (int dropper = 0; dropper < kDroppers; ++dropper)
			linked[dropper] = &blocks[dropper * (kDrops + 1)];

		std::atomic<bool> stop = false;
		std::atomic<int> freed = 0, lateReads = 0;
		std::vector<std::thread> readers, droppers;
		for (int i = 0; i < kReaders; ++i)
			readers.emplace_back([&] {
				const int slot = epochs.Claim();
				while (!stop.load(std::memory_order_relaxed)) {
					epochs.Begin(slot);
					for (auto& link : linked) {
						const auto* block = link.load(std::memory_order_acquire);
						for (int read = 0; read < 16; ++read)
							if (block->state.load(std::memory_order_relaxed) != kAlive)
								++lateReads;
					}
					epochs.End(slot);
				}
			});
		const auto free = [&](Entry& a_entry) {
			Free(a_entry);
			++freed;
		};
		for (int dropper = 0; dropper < kDroppers; ++dropper)
			droppers.emplace_back([&, dropper] {
				for (int drop = 0; drop < kDrops; ++drop) {
					auto* old = &blocks[dropper * (kDrops + 1) + drop];
					linked[dropper].store(old + 1, std::memory_order_release);  // unlinks the old one
					frees.Drain(epochs, free);
					frees.Push(Of(*old, epochs.Stamp()));
				}
			});
		for (auto& thread : droppers)
			thread.join();
		stop = true;
		for (auto& thread : readers)
			thread.join();
		frees.Drain(epochs, free);
		Check(lateReads == 0, "no reader sees a freed block");
		Check(freed == kDroppers * kDrops, "every dropped block is freed once");
	}
}

int main()
{
	WaitsForTheRun();
	SlotsRunOut();
	Threads();
	if (!failures)
		std::printf("all passed\n");
	return failures ? 1 : 0;
}
