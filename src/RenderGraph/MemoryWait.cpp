#include "RenderGraph/MemoryWait.h"

#include "RenderGraph/Native/RenderThread.h"

#include <atomic>
#include <thread>

namespace RenderGraph
{
	namespace
	{
		constexpr std::chrono::milliseconds kLongestPause{ 250 };
		// Long enough for a load to settle. A thread that waits may hold what the main thread needs, so not forever.
		constexpr std::chrono::seconds kLimit{ 20 };

		std::mutex g_turn;
		// The last wait ended without memory. Until one succeeds, the next ones try only once more: a load of a thousand textures must not
		// wait for each.
		std::atomic<bool> g_gaveUp{ false };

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

	MemoryWait::MemoryWait(std::string_view a_what, std::string_view a_why) :
		turn(g_turn), what(a_what), start(std::chrono::steady_clock::now()), limit(g_gaveUp.load(std::memory_order_relaxed) ? std::chrono::milliseconds(0) : kLimit)
	{
		logger::warn("[Memory] no memory for {}: waiting for some to come free ({}). System memory: {}", what, a_why, SystemMemory());
	}

	MemoryWait::~MemoryWait()
	{
		const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		g_gaveUp.store(!succeeded, std::memory_order_relaxed);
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
