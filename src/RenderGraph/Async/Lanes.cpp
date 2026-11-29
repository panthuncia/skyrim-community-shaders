// Lanes: CS's shared scheduler and the lanes that run on it.
#include "RenderGraph/Async/Lanes.h"

#include "RenderGraph/Engine/Engine.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Switches.h"
#include "Scheduling/EngineJobs.h"

#include <ORGModuleServices/Async/SchedulerTaskService.h>
#include <Render/Runtime/ITaskService.h>

#include <array>
#include <chrono>
#include <string>
#include <string_view>

namespace RenderGraph::Frame
{
	namespace
	{
		// The threads outside the scheduler that run most of the time (cpu-scheduling.md, S-5): the main thread, and in graph mode
		// the native render thread or guest's DXVK command-stream thread. GraphMode is read once and is set at plugin load, before
		// the scheduler's first use.
		unsigned HotThreads()
		{
			return Engine::GraphMode() ? 2u : 1u;
		}

		/**
		 * @brief CS_SCHED_STATS=1: every 10 s, how long the enqueues from threads outside the arenas took (cpu-scheduling.md, Q-4: a
		 * launcher thread only if their 99th percentile passes 0.1 ms). A delayed job on the scheduler, so it adds no thread.
		 */
		void ReportExternalEnqueues(Executor& a_executor, org::async::Scope a_scope)
		{
			static std::array<std::uint64_t, Executor::kEnqueueBuckets> last{};
			const auto stats = a_executor.GetStatistics();
			std::array<std::uint64_t, Executor::kEnqueueBuckets> delta{};
			std::uint64_t total = 0;
			for (std::size_t b = 0; b < delta.size(); ++b) {
				delta[b] = stats.externalEnqueues[b] - last[b];
				total += delta[b];
			}
			last = stats.externalEnqueues;
			// The upper bound of the bucket that holds a percentile: bucket b is under 2^b microseconds.
			const auto percentile = [&](double a_share) {
				std::uint64_t seen = 0;
				for (std::size_t b = 0; b < delta.size(); ++b) {
					seen += delta[b];
					if (static_cast<double>(seen) >= a_share * static_cast<double>(total))
						return std::uint64_t(1) << b;
				}
				return std::uint64_t(1) << (delta.size() - 1);
			};
			if (total)
				logger::info("[Scheduler] external enqueues in 10 s: {}, p50 under {} us, p99 under {} us, max since start {:.1f} us", total,
					percentile(0.5), percentile(0.99), static_cast<double>(stats.maxExternalEnqueueNanoseconds) / 1000.0);
			if (!a_executor.ScheduleAfter(a_scope, std::chrono::seconds(10), Executor::Preparation.lane, Executor::Preparation.domain,
					"scheduler statistics", [&a_executor, a_scope](const org::async::TaskContext&) { ReportExternalEnqueues(a_executor, a_scope); }))
				RenderGraph::Fatal("scheduler", "the statistics report was refused");
		}
	}

	unsigned PreparationWorkers()
	{
		return SharedExecutor().Workers();
	}

	Executor& SharedExecutor()
	{
		// Never destroyed, because joining threads in a DLL's static destruction, under the loader lock after ExitProcess ended them, is unreliable.
		static auto* executor = [] {
			Executor::Desc desc;
			desc.hotThreads = HotThreads();
			desc.namePrefix = "CS";
			// Skyrim's job lists (Scheduling::EngineJobs) run on host threads, a fixed set out of the workers. Two workers stay at
			// least: a frame values job waits for its turn behind another frame job, so one worker deadlocks (4 CPUs, 2026-11-29).
			const unsigned free = Executor::DefaultWorkers(desc.hotThreads);
			desc.hostThreads = Scheduling::EngineJobs::HostThreads(free);
			desc.workers = (std::max)(2u, free - desc.hostThreads);
			auto* made = new Executor(std::move(desc));
			// No world frame renders before the first one does: the startup compiles may take every worker (Q-2). FrameDriver sets it
			// from each render frame's snapshot from then on.
			made->SetBackgroundWide(true);
			logger::info(
				"[Scheduler] oneTBB: {} workers ({} hot threads); at once: {} frame-critical, {} preparation, {} background ({} while no world frame "
				"renders) jobs; {} host threads for Skyrim's job lists; {} blocking threads",
				made->Workers(), HotThreads(), made->FrameJobs(), made->Workers(Executor::Preparation.domain), made->BackgroundLimit(), made->Workers(), made->HostJobs(),
				made->Workers(Executor::Streaming.domain));
			if (Switches::On("CS_SCHED_STATS"))
				ReportExternalEnqueues(*made, made->CreateScope("scheduler statistics"));
			return made;
		}();
		return *executor;
	}

	bool OnExecutorThread()
	{
		return Executor::OnSchedulerThread();
	}

	bool OnExecutorThread(org::async::TaskClass a_class)
	{
		const auto current = Executor::CurrentClass();
		return current && current->domain == a_class.domain;
	}

	std::shared_ptr<org::runtime::ITaskService> OrgTaskService()
	{
		// Never destroyed, as the scheduler it runs on.
		// A task that throws is fatal. ORG's tasks never go to the blocking lane: its jobs may wait on the graph's locks (a texture
		// window's immediate submission waits for the sequencer), and an ORG task behind them, such as a command-list pool's reset that a
		// submission waits for while it holds the sequencer, deadlocked the render thread (2026-11-21).
		static auto* service = new std::shared_ptr<org::runtime::ITaskService>(org::async::CreateSchedulerTaskService(SharedExecutor(),
			{ [](std::string_view a_error) { RenderGraph::Fatal("ORG task", a_error); } }));
		return *service;
	}

	namespace
	{
		const org::async::Scope& DetachedScope()
		{
			// Never cancelled or waited for, as the executor is never destroyed.
			static const auto* scope = new org::async::Scope(SharedExecutor().CreateScope("CS detached work"));
			return *scope;
		}
	}

	bool Detach(org::async::TaskClass a_class, std::string_view a_name, std::function<void()> a_job)
	{
		return SharedExecutor().Dispatch(DetachedScope(), a_class, org::async::TaskDispatch::Cpu, a_name,
			[job = std::move(a_job)](const org::async::TaskContext&) { job(); });
	}

	bool DetachAfter(std::chrono::steady_clock::duration a_delay, org::async::TaskClass a_class, std::string_view a_name, std::function<void()> a_job)
	{
		return SharedExecutor().DispatchAfter(DetachedScope(), a_delay, a_class, a_name, [job = std::move(a_job)](const org::async::TaskContext&) { job(); });
	}

	LaneDesc FatalOnRefusal(LaneDesc a_desc)
	{
		if (!a_desc.refused)
			a_desc.refused = [name = a_desc.name] {
				RenderGraph::Fatal("lanes", fmt::format("the {} lane stopped: its task was refused or its work threw", name));
			};
		return a_desc;
	}

	org::async::SerializedTaskPump& MakeLane(LaneDesc a_desc, std::function<void()> a_drain)
	{
		// Never destroyed: a completion may still wake it while the process tears down.
		return org::async::MakeLane(SharedExecutor(), FatalOnRefusal(std::move(a_desc)), std::move(a_drain));
	}
}
