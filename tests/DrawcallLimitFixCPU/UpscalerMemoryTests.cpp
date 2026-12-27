// When an upscaler that was switched off is freed (UpscalerMemory): never while an evaluate of it can still run.

#include "Features/Upscaling/UpscalerMemory.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <utility>
#include <vector>

namespace
{
	using Kind = UpscalerMemory::Kind;

	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "UpscalerMemoryTests: %s\n", a_what);
		std::abort();
	}

	struct Ended
	{
		Kind kind;
		std::uint64_t use;
	};

	std::vector<Ended> Take(UpscalerMemory& a_memory)
	{
		std::vector<Ended> ended;
		a_memory.TakeEnded([&](Kind a_kind, std::uint64_t a_use) { ended.push_back({ a_kind, a_use }); });
		return ended;
	}

	bool Free(UpscalerMemory& a_memory, const Ended& a_ended)
	{
		return a_memory.Free(a_ended.kind, a_ended.use, [] {});
	}

	void Evaluate(const std::shared_ptr<const UpscalerMemory::Use>& a_use)
	{
		a_use->Record([] {});
	}

	void Orders()
	{
		{
			UpscalerMemory memory;
			auto inFlight = memory.Hold(Kind::DLSS);
			Evaluate(inFlight);
			memory.KeepOnly(Kind::DLSS);
			Require(Take(memory).empty(), "an upscaler that runs is kept");
			memory.KeepOnly(std::nullopt);
			Require(Take(memory).empty(), "one with an evaluate in flight is kept");
			inFlight.reset();
			const auto ended = Take(memory);
			Require(ended.size() == 1 && ended[0].kind == Kind::DLSS && Free(memory, ended[0]), "it is freed after its last evaluate");
			Require(!Free(memory, ended[0]), "and once only");
			Require(Take(memory).empty(), "an end is reported once");
		}
		{
			UpscalerMemory memory;
			auto first = memory.Hold(Kind::DLSS);
			Evaluate(first);
			memory.KeepOnly(Kind::FSR);
			const auto again = memory.Hold(Kind::DLSS);
			Require(again == first, "chosen again with an evaluate in flight, the same use goes on");
			first.reset();
			Require(Take(memory).empty(), "so nothing ends");
		}
		{
			UpscalerMemory memory;
			Evaluate(memory.Hold(Kind::DLSS));
			memory.KeepOnly(std::nullopt);
			const auto ended = Take(memory);
			Require(ended.size() == 1, "the use ended");
			const auto next = memory.Hold(Kind::DLSS);
			Evaluate(next);
			Require(!Free(memory, ended[0]), "a newer use's evaluate came before the free: the memory is that one's");
		}
		{
			UpscalerMemory memory;
			(void)memory.Hold(Kind::XeSS);
			memory.KeepOnly(std::nullopt);
			for (const auto& ended : Take(memory))
				Require(!Free(memory, ended), "one that never recorded has nothing to free");
		}
	}

	/** @brief Switches at random, with evaluates recorded, finished and freed on other threads. */
	void Threads()
	{
		UpscalerMemory memory;
		// What the plugin does: an evaluate makes the feature if there is none. gpu: the evaluates the GPU has not finished.
		struct Feature
		{
			std::atomic<int> gpu{ 0 };
			std::atomic<bool> made{ false };
		};
		std::array<Feature, 3> features;
		std::mutex mutex;
		std::deque<std::pair<Kind, std::shared_ptr<const UpscalerMemory::Use>>> queue;
		std::deque<Ended> frees;
		std::atomic<bool> stop{ false };
		std::atomic<int> freed{ 0 };
		const auto pop = [&](auto& a_queue, auto& a_out) {
			const std::scoped_lock lock(mutex);
			if (a_queue.empty())
				return false;
			a_out = std::move(a_queue.front());
			a_queue.pop_front();
			return true;
		};
		std::vector<std::thread> threads;
		for (int i = 0; i < 2; ++i)
			threads.emplace_back([&] {
				std::pair<Kind, std::shared_ptr<const UpscalerMemory::Use>> work;
				while (true) {
					if (!pop(queue, work)) {
						if (stop)
							return;
						std::this_thread::yield();
						continue;
					}
					auto& feature = features[static_cast<std::size_t>(work.first)];
					work.second->Record([&] {
						feature.made = true;
						++feature.gpu;
					});
					std::this_thread::yield();
					Require(feature.made, "the feature stays while the GPU runs an evaluate of it");
					--feature.gpu;
					work.second.reset();
				}
			});
		threads.emplace_back([&] {
			Ended ended{};
			while (true) {
				if (!pop(frees, ended)) {
					if (stop)
						return;
					std::this_thread::yield();
					continue;
				}
				memory.Free(ended.kind, ended.use, [&] {
					auto& feature = features[static_cast<std::size_t>(ended.kind)];
					Require(feature.gpu == 0, "nothing is freed while the GPU runs an evaluate of it");
					feature.made = false;
					++freed;
				});
			}
		});
		std::minstd_rand random(7);
		for (int frame = 0; frame < 50000; ++frame) {
			static int s_method = 0;
			if (random() % 8 == 0)
				s_method = static_cast<int>(random() % 4);
			const auto kind = s_method < 3 ? std::optional(static_cast<Kind>(s_method)) : std::nullopt;
			memory.KeepOnly(kind);
			memory.TakeEnded([&](Kind a_kind, std::uint64_t a_use) {
				const std::scoped_lock lock(mutex);
				frees.push_back({ a_kind, a_use });
			});
			if (kind) {
				// As the frames in flight are limited, so are the evaluates.
				while ([&] {
					const std::scoped_lock lock(mutex);
					return queue.size() >= 4;
				}())
					std::this_thread::yield();
				auto use = memory.Hold(*kind);
				const std::scoped_lock lock(mutex);
				queue.emplace_back(*kind, std::move(use));
			}
		}
		stop = true;
		for (auto& thread : threads)
			thread.join();
		Require(freed > 0, "something was freed");
		memory.KeepOnly(std::nullopt);
		for (const auto& ended : Take(memory))
			memory.Free(ended.kind, ended.use, [&] { features[static_cast<std::size_t>(ended.kind)].made = false; });
		for (const auto& ended : frees)
			memory.Free(ended.kind, ended.use, [&] { features[static_cast<std::size_t>(ended.kind)].made = false; });
		for (const auto& feature : features)
			Require(!feature.made, "in the end every upscaler is freed");
	}
}

int main()
{
	Orders();
	Threads();
	return 0;
}
