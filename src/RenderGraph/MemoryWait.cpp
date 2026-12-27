#include "RenderGraph/MemoryWait.h"

#include "RenderGraph/Native/RenderThread.h"
#include "Snapshot/Publication.h"

#include <array>
#include <atomic>
#include <thread>

namespace RenderGraph
{
	namespace
	{
		constexpr std::chrono::milliseconds kLongestPause{ 250 };
		// Long enough for a load to settle. A thread that waits may hold what the main thread needs, so not forever.
		constexpr std::chrono::seconds kLimit{ 20 };

		// A turn for each need: what the game can't do without must not queue behind a thousand textures.
		std::array<std::mutex, 2> g_turns;
		// The load in which a wait for something the game can do without ended without memory, plus one. Until such a wait succeeds or another
		// load begins, the next ones try only once more: a load of a thousand textures must not wait for each.
		std::atomic<std::uint64_t> g_gaveUpIn{ 0 };

		std::uint64_t ThisLoad() { return Snapshot::LoadEpoch() + 1; }

		std::chrono::milliseconds LimitFor(MemoryNeed a_need)
		{
			const bool gaveUp = a_need == MemoryNeed::CanDoWithout && g_gaveUpIn.load(std::memory_order_relaxed) == ThisLoad();
			return gaveUp ? std::chrono::milliseconds(0) : kLimit;
		}

		/** @brief What Windows can still promise to programs: allocations in system memory fail when this runs out, with RAM still free. */
		std::string SystemMemory()
		{
			MEMORYSTATUSEX status{ .dwLength = sizeof(MEMORYSTATUSEX) };
			if (!GlobalMemoryStatusEx(&status))
				return "unknown";
			constexpr auto mib = [](DWORDLONG a_bytes) { return a_bytes >> 20; };
			return fmt::format("{} of {} MiB of RAM free, {} of {} MiB left with the page file", mib(status.ullAvailPhys), mib(status.ullTotalPhys),
				mib(status.ullAvailPageFile), mib(status.ullTotalPageFile));
		}
	}

	bool MemoryWait::Allowed() { return !Engine::Native::RenderThread::OnRenderThread(); }

	MemoryWait::MemoryWait(std::string_view a_what, std::string_view a_why, MemoryNeed a_need) :
		turn(g_turns[static_cast<std::size_t>(a_need)]), what(a_what), need(a_need), start(std::chrono::steady_clock::now()), limit(LimitFor(a_need))
	{
		logger::warn("[Memory] no memory for {}: waiting for some to come free ({}). System memory: {}", what, a_why, SystemMemory());
	}

	MemoryWait::~MemoryWait()
	{
		const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		if (need == MemoryNeed::CanDoWithout)
			g_gaveUpIn.store(succeeded ? 0 : ThisLoad(), std::memory_order_relaxed);
		if (succeeded)
			logger::info("[Memory] {} has its memory after {} ms", what, took);
		else
			logger::error("[Memory] none came free for {} in {} ms. System memory: {}", what, took, SystemMemory());
	}

	bool MemoryWait::Next()
	{
		std::this_thread::sleep_for(pause);
		pause = (std::min)(2 * pause, kLongestPause);
		return std::chrono::steady_clock::now() - start < limit;
	}

	void MemoryWait::Succeeded() { succeeded = true; }
}
