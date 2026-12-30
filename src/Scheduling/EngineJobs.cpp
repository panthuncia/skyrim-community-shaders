#include "Scheduling/EngineJobs.h"

#include "RenderGraph/Fatal.h"
#include "Scheduling/EngineTrace.h"
#include "StallProbe.h"
#include "Testing/Testing.h"
#include "Utils/Clocks.h"

namespace Scheduling::EngineJobs
{
	namespace
	{
		// Set before the first list begins, when its provider runs the job lists.
		const TSF_EngineJobsApi* g_api = nullptr;

		thread_local std::uint32_t t_depth = 0;

		[[noreturn]] void Fail(std::string_view a_why) { RenderGraph::Fatal("engine jobs", a_why); }

		void OnListBegins(const TSF_EngineList* a_list, void*) { EngineTrace::ListBegins(a_list->list, a_list->round, a_list->entries); }

		thread_local std::int64_t t_jobStart = 0;  // the stall probe's: when this thread's running entry began, or the entry before it ended

		struct Run
		{
			EngineTrace::RunScope trace;
			std::int64_t outerStart = t_jobStart;
		};
		static_assert(sizeof(Run) <= sizeof(std::uintptr_t) * TSF_ENGINE_SCRATCH_WORDS && alignof(Run) <= alignof(std::uintptr_t));

		void OnRunBegins(std::uintptr_t* a_scratch, void*)
		{
			++t_depth;
			::new (static_cast<void*>(a_scratch)) Run();
			if (StallProbe::On())
				t_jobStart = Util::ClockTicks();
		}

		void OnRunEnds(std::uintptr_t* a_scratch, void*)
		{
			auto* const run = std::launder(reinterpret_cast<Run*>(a_scratch));
			t_jobStart = run->outerStart;
			run->~Run();
			--t_depth;
		}

		void OnListWaited(const TSF_EngineWait* a_wait, void*)
		{
			EngineTrace::ListWaited({ .start = a_wait->start, .end = a_wait->end, .blocked = a_wait->blocked, .round = a_wait->round, .list = a_wait->list, .helps = a_wait->helped != 0 });
		}

		void OnEntry(const TSF_EngineEntry* a_entry, void*)
		{
			EngineTrace::EntryEnds(a_entry->list, a_entry->round, a_entry->function, a_entry->depth, a_entry->marker != 0);
			if (StallProbe::On()) {
				const auto now = Util::ClockTicks();
				if (!a_entry->marker)
					StallProbe::JobEnds(a_entry->function, now - t_jobStart);
				t_jobStart = now;
			}
		}

		void Report()
		{
			if (!Installed())
				return;
			TSF_EngineJobsState state{ .size = sizeof(TSF_EngineJobsState) };
			g_api->GetState(&state);
			TSF_EngineListStatistics sum{};
			g_api->EnumerateLists([](const TSF_EngineListStatistics* a_list, void* a_user) {
				auto& total = *static_cast<TSF_EngineListStatistics*>(a_user);
				total.ran += a_list->ran;
				total.markers += a_list->markers;
				total.rounds += a_list->rounds;
				total.tasks += a_list->tasks;
				total.waits += a_list->waits;
				total.blocks += a_list->blocks;
				total.blockedNs += a_list->blockedNs;
			},
				&sum);
			logger::info("[EngineJobs] {} rounds, {} jobs and {} markers in {} tasks on {} workers; {} waits, {} blocked for {:.1f} ms",
				sum.rounds, sum.ran - sum.markers, sum.markers, sum.tasks, state.threads, sum.waits, sum.blocks, sum.blockedNs / 1e6);
		}
	}

	void Attach(const TSF_EngineJobsApi& a_api)
	{
		TSF_EngineJobsState state{ .size = sizeof(TSF_EngineJobsState) };
		if (a_api.GetState(&state) != TSF_OK || state.state != TSF_ENGINE_JOBS_INSTALLED)
			return;
		const TSF_EngineObserver observer{
			.size = sizeof(TSF_EngineObserver),
			.listBegins = &OnListBegins,
			.runBegins = &OnRunBegins,
			.runEnds = &OnRunEnds,
			.entryRan = &OnEntry,
			.listWaited = &OnListWaited,
		};
		g_api = &a_api;
		if (a_api.AddObserver(&observer, nullptr) != TSF_OK)
			Fail("the shared task scheduler has no room for CS's observer of the job lists");
		::Testing::RegisterExitReport(Report);
	}

	bool InJob() noexcept { return t_depth != 0; }

	bool Installed() noexcept { return g_api != nullptr; }

	const char* ListName(std::uint32_t a_list) noexcept { return g_api ? g_api->ListName(a_list) : ""; }
}
