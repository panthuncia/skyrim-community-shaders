#include "Utils/GameThread.h"

#include "StallProbe.h"

#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/RenderThread.h"
#include "Snapshot/EngineReads.h"
#include "Testing/Testing.h"

#include <array>
#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace GameThread
{
	namespace
	{
		struct Task
		{
			std::string_view what;  // a literal of kWriteSpecs
			std::function<void()> run;
		};

		struct Queue
		{
			std::mutex mutex;
			std::vector<Task> tasks;
			std::set<std::string, std::less<>> unsafe;                // ExpectWritable's names, logged once each
			std::array<bool, kWriteSpecs.size()> besideJobsLogged{};  // the writes a BesideJobsScope queued, logged once each
		};

		Queue& Get()
		{
			static Queue s_queue;
			return s_queue;
		}

		std::atomic<bool> g_installed{ false };
		std::atomic<std::uint64_t> g_unsafe{ 0 };
		std::atomic<std::uint64_t> g_besideJobsQueued{ 0 };  // writes a BesideJobsScope queued, for the test report
		thread_local std::uint32_t t_taskDepth = 0;
		thread_local std::uint32_t t_besideJobsDepth = 0;

		/** @brief Whether this thread is running a queued task now. */
		bool InTask() noexcept
		{
			return t_taskDepth != 0;
		}
	}

	void RunQueued()
	{
		std::vector<Task> tasks;
		{
			auto& queue = Get();
			std::scoped_lock lock(queue.mutex);
			tasks.swap(queue.tasks);
		}
		for (auto& task : tasks) {
			++t_taskDepth;
			const StallProbe::SlowScope slow(task.what.data());
			task.run();
			--t_taskDepth;
		}
	}

	void Install()
	{
		if (g_installed.exchange(true))
			return;
		if (!RenderGraph::Engine::MainTick::AddIdle("the game-thread command queue", RunQueued))
			RenderGraph::Fatal("game-thread queue", "the frame-job wait is not hooked, so the UI's engine writes would never run");
		::Testing::RegisterExitReport([] {
			::Testing::SetReport("unsafe_engine_writes", g_unsafe.load(std::memory_order_relaxed));
			::Testing::SetReport("beside_jobs_writes", g_besideJobsQueued.load(std::memory_order_relaxed));
		});
	}

	bool CanWriteNow() noexcept
	{
		return InTask() || (::FrameAnchors::IsMainThread() && !InUiFrame() && t_besideJobsDepth == 0);
	}

	BesideJobsScope::BesideJobsScope() noexcept
	{
		++t_besideJobsDepth;
	}

	BesideJobsScope::~BesideJobsScope()
	{
		--t_besideJobsDepth;
	}

	void Write(GameWrite a_write, std::function<void()> a_task)
	{
		const auto& spec = Spec(a_write);
		if (spec.lands == Lands::kNowOrMainTick && CanWriteNow()) {
			a_task();
			return;
		}
		const bool besideJobs = t_besideJobsDepth != 0 && ::FrameAnchors::IsMainThread() && !InUiFrame() && !InTask();
		if (besideJobs)
			g_besideJobsQueued.fetch_add(1, std::memory_order_relaxed);
		bool first = false;
		{
			auto& queue = Get();
			std::scoped_lock lock(queue.mutex);
			first = besideJobs && !std::exchange(queue.besideJobsLogged[static_cast<std::size_t>(a_write)], true);
			queue.tasks.push_back({ spec.what, std::move(a_task) });
		}
		if (first)
			logger::info("[GameThread] queued from beside the frame's jobs (it lands at the main tick): {}", spec.what);
	}

	UiFrameScope::UiFrameScope() noexcept
	{
		Snapshot::EngineReads::EnterUiFrame();
	}

	UiFrameScope::~UiFrameScope()
	{
		Snapshot::EngineReads::LeaveUiFrame();
	}

	bool InUiFrame() noexcept
	{
		return Snapshot::EngineReads::InUiFrame();
	}

	void ExpectWritable(std::string_view a_what)
	{
		if (InTask())
			return;
		const bool mainUnsafe = ::FrameAnchors::IsMainThread() && (InUiFrame() || t_besideJobsDepth != 0);
		if (!mainUnsafe && !RenderGraph::Engine::Native::RenderThread::OnRenderThread())
			return;
		g_unsafe.fetch_add(1, std::memory_order_relaxed);
		{
			auto& queue = Get();
			std::scoped_lock lock(queue.mutex);
			if (!queue.unsafe.emplace(a_what).second)
				return;
		}
		const char* where = InUiFrame() ? "the ImGui frame" : mainUnsafe ? "the render half beside the frame's jobs" :
		                                                                   "the render thread";
		logger::error("[GameThread] an engine write from {} outside GameThread::Write: {}", where, a_what);
		::Testing::ReportUnsafeWrite(where, a_what);
	}

	std::uint64_t UnsafeWrites() noexcept
	{
		return g_unsafe.load(std::memory_order_relaxed);
	}
}
