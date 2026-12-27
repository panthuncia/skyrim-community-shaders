#include "Scheduling/EngineJobs.h"

#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "Scheduling/EngineTrace.h"
#include "StallProbe.h"
#include "Testing/Testing.h"

// Addresses and layouts are from Ghidra (AE 1.6.1170 and SE 1.5.97).

namespace Scheduling::EngineJobs
{
	namespace
	{
		using List = RE::BSJobs::JobListLocal;

		// The framework's interface, once its provider runs the job lists. Set before the first list begins.
		const TSF_EngineJobsApi* g_api = nullptr;

		/** @brief A stall probe thunk and its calls, against the jobs the hook saw run through it. */
		struct Watched
		{
			std::uintptr_t thunk = 0;
			std::uintptr_t original = 0;  // the engine's job function the thunk times
			const std::atomic<std::uint64_t>* calls = nullptr;
			const char* name = nullptr;
			std::atomic<std::uint64_t> seen{ 0 };
		};
		std::array<Watched, kMaxWatchedJobs> g_watched;
		std::atomic<std::uint32_t> g_watchedCount{ 0 };
		std::uint64_t g_frameChecks = 0;
		std::uint64_t g_frameChecksSkipped = 0;

		// The render-safe barrier. The serving lists are resolved once at kDataLoaded: list 1 counts the frame-job updates, list 4's
		// entries before "Wait For Shadow Culling" make the barrier. Only the serving thread begins them.
		std::atomic<const List*> g_frameList{ nullptr };
		std::atomic<const List*> g_sceneList{ nullptr };
		std::uint32_t g_barrierEntries = 0;            // list 4's entries before the shadow-culling wait
		std::atomic<std::uint32_t> g_barrierRan{ 0 };  // of those, run in the open round
		std::atomic<bool> g_barrierOpen{ false };      // list 4's round is open and its barrier has not fired
		std::atomic<std::uint64_t> g_frameRounds{ 0 };
		std::atomic<std::uint64_t> g_renderSafeRounds{ 0 };
		std::atomic<RenderSafeFn> g_renderSafeFn{ nullptr };
		std::uint64_t g_barrierChecks = 0;

		// The test runner's call for the next entry the barrier waits for (RunBeforeRenderSafe). The entry that takes it owns it.
		std::atomic<std::function<void()>*> g_beforeRenderSafe{ nullptr };

		// The runs of a list's entries that this thread is in.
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

		/** @brief The serving thread has joined its lists, so the counts of the update's jobs are final. Main thread. */
		bool ServingIdle()
		{
			const auto* serving = RE::JobListManager::ServingThread::GetSingleton();
			if (!serving)
				return false;
			const auto& data = serving->GetServingThreadRuntimeData();
			return data.states[1] == RE::JobListManager::kNone && !data.bProcessing;
		}

		static_assert(sizeof(EngineTrace::RunScope) <= sizeof(std::uintptr_t) * TSF_ENGINE_SCRATCH_WORDS && alignof(EngineTrace::RunScope) <= alignof(std::uintptr_t));

		void OnRunBegins(std::uintptr_t* a_scratch, void*)
		{
			++t_depth;
			::new (static_cast<void*>(a_scratch)) EngineTrace::RunScope();
		}

		void OnRunEnds(std::uintptr_t* a_scratch, void*)
		{
			std::launder(reinterpret_cast<EngineTrace::RunScope*>(a_scratch))->~RunScope();
			--t_depth;
		}

		void OnListWaited(const TSF_EngineWait* a_wait, void*)
		{
			EngineTrace::ListWaited({ .start = a_wait->start, .end = a_wait->end, .blocked = a_wait->blocked, .round = a_wait->round, .list = a_wait->list, .helps = a_wait->helped != 0 });
		}

		/** @brief After each entry. Any thread that runs a list. */
		void OnEntry(const TSF_EngineEntry* a_entry, void*)
		{
			EngineTrace::EntryEnds(a_entry->list, a_entry->round, a_entry->function, a_entry->depth, a_entry->marker != 0);
			// The render-safe barrier: the last of list 4's entries before its shadow-culling wait. Each runs once per round.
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
			for (std::uint32_t i = 0, n = g_watchedCount.load(std::memory_order_acquire); i < n; ++i)
				if (g_watched[i].thunk == a_entry->function) {
					++g_watched[i].seen;
					break;
				}
		}

		void Report()
		{
			if (!Installed())
				return;
			TSF_EngineJobsState state{ .size = sizeof(TSF_EngineJobsState) };
			g_api->GetState(&state);
			std::vector<TSF_EngineListStatistics> lists;
			g_api->EnumerateLists([](const TSF_EngineListStatistics* a_list, void* a_user) { static_cast<decltype(lists)*>(a_user)->push_back(*a_list); }, &lists);
			std::ranges::sort(lists, std::ranges::greater{}, &TSF_EngineListStatistics::ran);
			TSF_EngineListStatistics sum{};
			nlohmann::json json = nlohmann::json::array();
			for (const auto& list : lists) {
				sum.ran += list.ran;
				sum.markers += list.markers;
				sum.signOffs += list.signOffs;
				sum.rounds += list.rounds;
				sum.stale += list.stale;
				sum.tasks += list.tasks;
				sum.requeues += list.requeues;
				sum.late += list.late;
				sum.waits += list.waits;
				sum.blocks += list.blocks;
				sum.blockedNs += list.blockedNs;
				logger::info(
					"[EngineJobs] list '{}': {} rounds ({} dispatched as {} tasks for {} asked workers, {} inline), {} jobs and {} markers, {} sign-offs, {} stalls, {} stall "
					"wakes, {} re-enqueued (at most {} a round), {} late tasks, {} stale; {} waits ({} on host threads), {} blocked for {:.1f} ms; up to {} entries, "
					"priority {}",
					list.name, list.rounds, list.dispatched, list.tasks, list.wakes, list.inlined, list.ran - list.markers, list.markers, list.signOffs, list.stalls,
					list.stallWakes, list.requeues, list.maxRoundRequeues, list.late, list.stale, list.waits, list.hostWaits, list.blocks, list.blockedNs / 1e6,
					list.maxEntries, list.priority);
				json.push_back({ { "name", list.name }, { "rounds", list.rounds }, { "dispatched", list.dispatched }, { "tasks", list.tasks }, { "wakes", list.wakes },
					{ "inline", list.inlined }, { "jobs", list.ran - list.markers }, { "markers", list.markers }, { "sign_offs", list.signOffs }, { "stalls", list.stalls },
					{ "stall_wakes", list.stallWakes }, { "requeues", list.requeues }, { "max_round_requeues", list.maxRoundRequeues }, { "late", list.late },
					{ "stale", list.stale }, { "waits", list.waits }, { "host_waits", list.hostWaits }, { "blocks", list.blocks }, { "blocked_ms", list.blockedNs / 1e6 } });
			}
			// The line cs-test reads.
			logger::info(
				"[EngineJobs] {} lists, {} rounds, {} jobs and {} markers, {} sign-offs, {} stale; every round matched the engine's bookkeeping; frame-job checks {} ({} skipped while "
				"the serving thread ran)",
				lists.size(), sum.rounds, sum.ran - sum.markers, sum.markers, sum.signOffs, sum.stale, g_frameChecks, g_frameChecksSkipped);
			logger::info(
				"[EngineJobs] {} tasks on {} workers, {} re-enqueued at sync points, {} late; {} waits, {} blocked for {:.1f} ms; RunJobsInternal calls: Submit inline {}, tasks {}, "
				"waiters {}",
				sum.tasks, state.threads, sum.requeues, sum.late, sum.waits, sum.blocks, sum.blockedNs / 1e6, state.inlineRuns, state.taskRuns, state.waiterRuns);
			logger::info("[EngineJobs] render-safe barrier: {} of {} frame rounds, after {} entries of list 4; checked at {} update ends", g_renderSafeRounds.load(),
				g_frameRounds.load(), g_barrierEntries, g_barrierChecks);
			::Testing::SetReport("engine_jobs", { { "lists", std::move(json) }, { "rounds", sum.rounds }, { "jobs", sum.ran - sum.markers }, { "markers", sum.markers }, { "sign_offs", sum.signOffs },
													{ "stale", sum.stale }, { "frame_checks", g_frameChecks }, { "tasks", sum.tasks }, { "workers", state.threads }, { "requeues", sum.requeues },
													{ "late", sum.late }, { "waits", sum.waits }, { "blocks", sum.blocks }, { "blocked_ms", sum.blockedNs / 1e6 },
													{ "frame_rounds", g_frameRounds.load() }, { "render_safe_rounds", g_renderSafeRounds.load() } });
		}

		/** @brief "Wait For Shadow Culling" (AE 0x1406d2800, SE 0x140640130): mov edx,5; lea ecx,[rdx-4]; jmp WaitForJobTask. */
		bool IsShadowCullingWait(std::uintptr_t a_fn)
		{
			for (std::uint32_t i = 0, n = g_watchedCount.load(std::memory_order_acquire); i < n; ++i)
				if (g_watched[i].thunk == a_fn)
					a_fn = g_watched[i].original;
			static constexpr std::array<std::uint8_t, 9> kBody = { 0xBA, 0x05, 0x00, 0x00, 0x00, 0x8D, 0x4A, 0xFC, 0xE9 };
			if (std::memcmp(reinterpret_cast<const void*>(a_fn), kBody.data(), kBody.size()) != 0)
				return false;
			const auto wait = REL::RelocationID(68167, 69516).address();
			return a_fn + 13 + *reinterpret_cast<const std::int32_t*>(a_fn + 9) == wait;
		}

		/**
		* @brief Finds the serving thread's seven lists (BSTArray of JobList*, SE 516843 / AE 403104) and list 4's shadow-culling
		* wait. Fatal unless the array holds seven lists and list 4 has that wait exactly once, after at least one entry.
		*/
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
		if (!::RenderGraph::Engine::MainTick::Add("the render-safe barrier's check", [] { CheckBarriers(); }))
			Fail("the frame-job wait is not hooked, so a missed render-safe barrier would go unseen");
	}

	bool InJob() noexcept { return t_depth != 0; }

	bool Installed() noexcept { return g_api != nullptr; }

	const char* ListName(std::uint32_t a_list) noexcept { return g_api ? g_api->ListName(a_list) : ""; }

	std::uintptr_t EngineFunction(std::uintptr_t a_function) noexcept
	{
		for (std::uint32_t i = 0, n = g_watchedCount.load(std::memory_order_acquire); i < n; ++i)
			if (g_watched[i].thunk == a_function)
				return g_watched[i].original;
		return a_function;
	}

	void WatchFrameJob(std::uintptr_t a_thunk, std::uintptr_t a_original, const std::atomic<std::uint64_t>* a_calls, const char* a_name)
	{
		const auto count = g_watchedCount.load(std::memory_order_relaxed);
		if (!Installed())
			return;
		if (count == g_watched.size())
			Fail(fmt::format("the stall probe watches more than {} frame jobs", kMaxWatchedJobs));
		auto& watched = g_watched[count];
		watched.thunk = a_thunk;
		watched.original = a_original;
		watched.calls = a_calls;
		watched.name = a_name;
		g_watchedCount.store(count + 1, std::memory_order_release);
	}

	void OnUpdateEnd()
	{
		const auto count = g_watchedCount.load(std::memory_order_acquire);
		if (!count)
			return;
		if (!ServingIdle()) {
			++g_frameChecksSkipped;
			return;
		}
		for (std::uint32_t i = 0; i < count; ++i) {
			const auto& watched = g_watched[i];
			const auto calls = watched.calls->load();
			const auto seen = watched.seen.load();
			if (calls != seen)
				Fail(fmt::format("the stall probe's {} ran {} times, the dispatch hook saw {}", watched.name, calls, seen));
		}
		++g_frameChecks;
	}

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

	void CheckBarriers()
	{
		if (!Installed() || !ServingIdle())
			return;
		const auto frames = g_frameRounds.load(std::memory_order_acquire), barriers = g_renderSafeRounds.load(std::memory_order_acquire);
		if (frames != barriers)
			Fail(fmt::format("{} frame-job rounds began and {} render-safe barriers fired: an update's list 4 ran without its barrier", frames, barriers));
		++g_barrierChecks;
	}
}
