// Lanes: CS's shared scheduler and the lanes that run on it.
#include "RenderGraph/Async/Lanes.h"

#include "RenderGraph/Fatal.h"
#include "Scheduling/TaskFramework.h"

#include <ORGModuleServices/Async/SchedulerTaskService.h>
#include <Render/Runtime/ITaskService.h>

#include <array>
#include <chrono>
#include <string>
#include <string_view>

namespace RenderGraph::Frame
{
	unsigned SharedWorkers()
	{
		return SharedExecutor().Workers();
	}

	Executor& SharedExecutor()
	{
		// Never destroyed, because joining threads in a DLL's static destruction, under the loader lock after ExitProcess ended them, is unreliable.
		static auto* executor = [] {
			const auto& framework = Scheduling::TaskFramework::Get();
			auto* made = new Executor(*framework.api, framework.client);
			const auto& budget = made->Budget();
			// The budget is fixed at the scheduler's first use in the process, by whichever plugin, so CS's render thread may have come too late.
			if (budget.hotThreads < 1 + framework.hotThreads)
				logger::warn("[Scheduler] another plugin started the shared scheduler before CS connected: it counts {} hot threads, not {}", budget.hotThreads,
					1 + framework.hotThreads);
			// cs-test reads the CPU count from this line and checks it against the run's affinity.
			logger::info(
				"[Scheduler] oneTBB: {} CPUs, {} workers ({} hot threads); at once: {} frame-critical, {} preparation, {} background ({} while no world "
				"frame renders) jobs; {} host threads for Skyrim's job lists, which also take preparation jobs (all but one); {} blocking threads",
				budget.cpus, budget.workers, budget.hotThreads, made->FrameJobs(), made->Workers(Executor::Preparation.domain), made->BackgroundLimit(),
				made->Workers(), budget.hostThreads, made->Workers(Executor::Streaming.domain));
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

	std::shared_ptr<org::runtime::ITaskService> GraphTaskService()
	{
		// Never destroyed, as the scheduler it runs on.
		// A task that throws is fatal. ORG's tasks never go to the blocking lane: its jobs may wait on the graph's locks (a texture
		// window's immediate submission waits for the sequencer), and an ORG task behind them, such as a command-list pool's reset that a
		// submission waits for while it holds the sequencer, deadlocked the render thread.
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
