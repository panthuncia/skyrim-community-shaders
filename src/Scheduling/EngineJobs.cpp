#include "Scheduling/EngineJobs.h"

#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "Scheduling/EngineTrace.h"
#include "StallProbe.h"
#include "Testing/Testing.h"
#include "Utils/Clocks.h"

namespace Scheduling::EngineJobs
{
	namespace
	{
		using List = RE::BSJobs::JobListLocal;

		// Set before the first list begins, when its provider runs the job lists.
		const TSF_EngineJobsApi* g_api = nullptr;

		// Resolved once at kDataLoaded. Only the serving thread begins these lists.
		std::atomic<const List*> g_frameList{ nullptr };
		std::atomic<const List*> g_sceneList{ nullptr };
		std::uint32_t g_barrierEntries = 0;            // list 4's before the shadow-culling wait
		std::atomic<std::uint32_t> g_barrierRan{ 0 };  // of those, run in the open round
		std::atomic<bool> g_barrierOpen{ false };      // list 4's round is open and its barrier has not fired
		std::atomic<std::uint64_t> g_frameRounds{ 0 };
		std::atomic<std::uint64_t> g_renderSafeRounds{ 0 };
		std::atomic<RenderSafeFn> g_renderSafeFn{ nullptr };

		// The entry that takes it owns it (RunBeforeRenderSafe).
		std::atomic<std::function<void()>*> g_beforeRenderSafe{ nullptr };

		thread_local std::uint32_t t_depth = 0;

		[[noreturn]] void Fail(std::string_view a_why) { RenderGraph::Fatal("engine jobs", a_why); }

		const char* NameOf(const List& a_list) { return a_list.name.empty() ? "(unnamed)" : a_list.name.c_str(); }

		void OnListBegins(const TSF_EngineList* a_list, void*)
		{
			if (a_list->engineList == g_frameList.load(std::memory_order_relaxed)) {
				g_frameRounds.fetch_add(1, std::memory_order_acq_rel);
			} else if (a_list->engineList == g_sceneList.load(std::memory_order_relaxed)) {
				g_barrierRan.store(0, std::memory_order_relaxed);
				g_barrierOpen.store(true, std::memory_order_release);
			}
			EngineTrace::ListBegins(a_list->list, a_list->round, a_list->entries);
		}

		void OnListEnds(const TSF_EngineList* a_list, void*)
		{
			if (a_list->engineList == g_sceneList.load(std::memory_order_relaxed) && g_barrierOpen.exchange(false, std::memory_order_acq_rel))
				Fail(fmt::format("list '{}' (round {}) ended and its render-safe barrier did not fire ({} of its {} entries ran)", ListName(a_list->list), a_list->round,
					g_barrierRan.load(), g_barrierEntries));
		}

		/** @brief The serving thread has joined its lists, so the update's job counts are final. Main thread. */
		bool ServingIdle()
		{
			const auto* serving = RE::JobListManager::ServingThread::GetSingleton();
			if (!serving)
				return false;
			const auto& data = serving->GetServingThreadRuntimeData();
			return data.states[1] == RE::JobListManager::kNone && !data.bProcessing;
		}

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
			// Each of the barrier's entries runs once per round.
			if (a_entry->engineList == g_sceneList.load(std::memory_order_relaxed) && a_entry->index < g_barrierEntries) {
				// Before this entry counts, so the barrier waits for the call.
				if (g_beforeRenderSafe.load(std::memory_order_relaxed))
					if (const std::unique_ptr<std::function<void()>> call{ g_beforeRenderSafe.exchange(nullptr, std::memory_order_acq_rel) })
						(*call)();
				if (g_barrierRan.fetch_add(1, std::memory_order_acq_rel) + 1 == g_barrierEntries && g_barrierOpen.exchange(false, std::memory_order_acq_rel)) {
					const auto barrier = g_renderSafeRounds.fetch_add(1, std::memory_order_acq_rel) + 1;
					StallProbe::OnLookHop(StallProbe::LookHop::Barrier, static_cast<float>(barrier));
					if (const auto fn = g_renderSafeFn.load(std::memory_order_acquire))
						fn(barrier);
				}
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
			logger::info("[EngineJobs] {} rounds, {} jobs and {} markers in {} tasks on {} workers; {} waits, {} blocked for {:.1f} ms; render-safe barrier {} of {} frame rounds",
				sum.rounds, sum.ran - sum.markers, sum.markers, sum.tasks, state.threads, sum.waits, sum.blocks, sum.blockedNs / 1e6, g_renderSafeRounds.load(), g_frameRounds.load());
		}

		/** @brief "Wait For Shadow Culling" (AE 39059, SE 38103): mov edx,5; lea ecx,[rdx-4]; jmp WaitForJobTask. */
		bool IsShadowCullingWait(std::uintptr_t a_fn)
		{
			static constexpr std::array<std::uint8_t, 9> kBody = { 0xBA, 0x05, 0x00, 0x00, 0x00, 0x8D, 0x4A, 0xFC, 0xE9 };
			if (std::memcmp(reinterpret_cast<const void*>(a_fn), kBody.data(), kBody.size()) != 0)
				return false;
			const auto wait = REL::RelocationID(68167, 69516).address();
			return a_fn + 13 + *reinterpret_cast<const std::int32_t*>(a_fn + 9) == wait;
		}

		/** @brief The serving thread's seven lists (BSTArray of JobList*). Fatal unless list 4 has its shadow-culling wait once, after an entry. */
		void ResolveServingLists()
		{
			const auto at = REL::RelocationID(516843, 403104).address();
			const auto* lists = *reinterpret_cast<const std::uintptr_t* const*>(at);
			const auto count = *reinterpret_cast<const std::uint32_t*>(at + 0x10);
			if (!lists || count != 7)
				Fail(fmt::format("the serving thread's lists are not made at kDataLoaded ({} lists), so the render-safe barrier cannot be found", lists ? count : 0));
			const auto* frame = *reinterpret_cast<const List* const*>(lists[0]);
			const auto* scene = *reinterpret_cast<const List* const*>(lists[3]);
			if (!frame || !scene)
				Fail("a serving list has no body at kDataLoaded");
			std::uint32_t wait = UINT32_MAX, waits = 0;
			for (std::uint32_t i = 0; i < scene->jobArray.size(); ++i)
				if (IsShadowCullingWait(reinterpret_cast<std::uintptr_t>(scene->jobArray[i].func))) {
					wait = std::min(wait, i);
					++waits;
				}
			if (waits != 1 || !wait)
				Fail(fmt::format("list 4 ('{}') has {} shadow-culling waits (first at entry {}); the render-safe barrier needs exactly one, after the list's first entry",
					NameOf(*scene), waits, wait));
			g_barrierEntries = wait;
			g_frameList.store(frame, std::memory_order_release);
			g_sceneList.store(scene, std::memory_order_release);
			logger::info("[EngineJobs] render-safe barrier: list 4 ('{}') after its {} entries before 'Wait For Shadow Culling'; frame rounds counted at list 1 ('{}')",
				NameOf(*scene), wait, NameOf(*frame));
		}

		/**
		 * @brief Main thread, after the frame-job wait. Fatal unless every list 1 round had its barrier: a missed one would hold the copy group, and
		 * everything behind it, forever.
		 */
		void CheckBarriers()
		{
			if (!Installed() || !ServingIdle())
				return;
			const auto frames = g_frameRounds.load(std::memory_order_acquire), barriers = g_renderSafeRounds.load(std::memory_order_acquire);
			if (frames != barriers)
				Fail(fmt::format("{} frame-job rounds began and {} render-safe barriers fired: an update's list 4 ran without its barrier", frames, barriers));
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
			.listEnds = &OnListEnds,
		};
		g_api = &a_api;
		if (a_api.AddObserver(&observer, nullptr) != TSF_OK)
			Fail("the shared task scheduler has no room for CS's observer of the job lists");
		::Testing::RegisterExitReport(Report);
	}

	void OnDataLoaded(const TSF_EngineJobsApi& a_api)
	{
		a_api.DataLoaded();
		if (!Installed())
			return;
		ResolveServingLists();
		if (!::RenderGraph::Engine::MainTick::Add("the render-safe barrier's check", CheckBarriers))
			Fail("the frame-job wait is not hooked, so a missed render-safe barrier would go unseen");
	}

	bool InJob() noexcept { return t_depth != 0; }

	bool Installed() noexcept { return g_api != nullptr; }

	const char* ListName(std::uint32_t a_list) noexcept { return g_api ? g_api->ListName(a_list) : ""; }

	void SetRenderSafeCallback(RenderSafeFn a_fn) noexcept { g_renderSafeFn.store(a_fn, std::memory_order_release); }

	std::uint64_t FrameRounds() noexcept { return g_frameRounds.load(std::memory_order_acquire); }

	bool BeforeRenderSafe() noexcept
	{
		return t_depth > 0 && g_renderSafeRounds.load(std::memory_order_acquire) < g_frameRounds.load(std::memory_order_acquire);
	}

	bool RunBeforeRenderSafe(std::function<void()> a_fn)
	{
		auto call = std::make_unique<std::function<void()>>(std::move(a_fn));
		std::function<void()>* none = nullptr;
		if (!Installed() || !g_beforeRenderSafe.compare_exchange_strong(none, call.get(), std::memory_order_acq_rel))
			return false;
		(void)call.release();
		return true;
	}

	std::uint64_t RenderSafeRounds() noexcept { return g_renderSafeRounds.load(std::memory_order_acquire); }
}
