#include "RenderGraph/MemoryWait.h"

#include "RenderGraph/Async/Executor.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/RenderThread.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Snapshot/Publication.h"
#include "Vram/Target.h"

#include <OpenRenderGraph/DeviceMemory.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Runtime.h>

namespace RenderGraph
{
	namespace
	{
		/** @brief The use and the budget of video memory, and what Windows can still promise to programs: system memory runs out when that does. */
		std::string DescribeFree()
		{
			constexpr auto mib = [](std::uint64_t a_bytes) { return a_bytes >> 20; };
			std::string text = "video memory unknown";
			if (rhi::ma::Budget local{}, system{}; org::memory::AllocatorBudget(local, system))
				text = fmt::format("{} of a {} MiB budget of video memory in use", mib(local.usageBytes), mib(local.budgetBytes));
			if (MEMORYSTATUSEX status{ .dwLength = sizeof(MEMORYSTATUSEX) }; GlobalMemoryStatusEx(&status))
				text += fmt::format(", {} of {} MiB of RAM free, {} of {} MiB left with the page file", mib(status.ullAvailPhys), mib(status.ullTotalPhys),
					mib(status.ullAvailPageFile), mib(status.ullTotalPageFile));
			return text;
		}

		/** @brief Whether this thread renders, so memory comes free only if it goes on: the render thread, or the one that presents without it. */
		bool Renders() { return Engine::Native::RenderThread::OnRenderThread() || FrameAnchors::IsRenderOwner(); }

		bool MayWait(MemoryNeed a_need) noexcept
		{
			if (Renders())
				return false;
			// Texture streaming's tick, which gives up detail, needs one of the executor's threads.
			return a_need == MemoryNeed::Must || !Frame::Executor::CurrentClass();
		}

		void Relieve() noexcept
		{
			// What the GPU finished with since the last frame's end. Only the thread that renders frees it.
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host || !FrameAnchors::IsRenderOwner())
				return;
			try {
				org::host::GetRuntime(*host).Retire();
			} catch (const std::exception& e) {
				logger::warn("[Memory] the finished resources could not be freed early: {}", e.what());
			}
		}

		void Wanted(std::int64_t a_bytes) noexcept
		{
			rhi::ma::Budget local{}, system{};
			if (a_bytes > 0) {
				org::memory::RefreshBudget();
				(void)org::memory::AllocatorBudget(local, system);
			}
			Vram::Target().Want(a_bytes, local.usageBytes);
		}
	}

	void InstallMemoryGate()
	{
		org::memory::SetGateHost({ .mayWait = MayWait, .relieve = Relieve, .wanted = Wanted, .load = []() noexcept { return Snapshot::LoadEpoch(); }, .describe = DescribeFree });
	}
}
