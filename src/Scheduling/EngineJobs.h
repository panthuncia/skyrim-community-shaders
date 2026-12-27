#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include <tsf/tsf_engine.h>

// What CS needs from Skyrim's job lists, which SSETaskSchedulingFramework runs as tasks on the scheduler's host threads
// (extern/SSETaskSchedulingFramework, src/engine/EngineJobs.h): an observer that makes the render-safe barrier, traces the lists for the
// diagnostic capture and checks the stall probe's frame-job thunks against the jobs that ran. The framework checks every list round
// (Begin to its Clear) against the engine's own bookkeeping, and a mismatch is fatal.

namespace Scheduling::EngineJobs
{
	/**
	* @brief Adds CS's observer, when the framework runs the job lists. Main thread, at kPostLoad after the election, before Main's init makes
	* the JobThreads, so every job list is seen from its first Begin.
	*/
	void Attach(const TSF_EngineJobsApi& a_api);

	/**
	* @brief The framework's own checks, which also raise the thread that serves the frame's lists above the workers, then finds the lists the
	* render-safe barrier needs. Fatal when they are not as expected. Main thread, at kDataLoaded.
	*/
	void OnDataLoaded(const TSF_EngineJobsApi& a_api);

	/** @brief Whether the calling thread runs a Skyrim job list's entries now: a host thread, or a list's Begin thread running it inline. Any thread. */
	bool InJob() noexcept;

	/** @brief Whether the job lists run as tasks, so that their rounds, entries and waits can be traced (EngineTrace). Any thread. */
	bool Installed() noexcept;

	/** @brief The name of the list with this number in EngineTrace's rows. It began at least once. Any thread. */
	const char* ListName(std::uint32_t a_list) noexcept;

	/** @brief The engine's function behind a stall probe's frame-job thunk (WatchFrameJob); any other address is returned as it is. Any thread. */
	std::uintptr_t EngineFunction(std::uintptr_t a_function) noexcept;

	/** @brief The most frame jobs WatchFrameJob takes. */
	inline constexpr std::size_t kMaxWatchedJobs = 64;

	/**
	* @brief The stall probe's frame-job thunk a_thunk (EngineZones), named a_name for as long as the process runs: a_calls
	* counts the calls it made. The dispatch hook counts the jobs it sees run through that thunk; OnUpdateEnd compares the
	* two. Main thread, at an update's end.
	*/
	void WatchFrameJob(std::uintptr_t a_thunk, std::uintptr_t a_original, const std::atomic<std::uint64_t>* a_calls, const char* a_name);

	/** @brief Main thread, at Main::Update's return: compares the watched frame jobs' counts. Fatal on a mismatch. */
	void OnUpdateEnd();

	/**
	* @brief The render-safe barrier. The serving thread runs its lists in
	* order, so when list 4 ("Main render scene") begins, list 3 ("Main prepare render": movement, animation, ragdolls) is done.
	* The barrier is the point in list 4's round where every entry before "Wait For Shadow Culling" has run: Quest for events,
	* UI, Process lists, the low list helpers and Script clear, with their sync markers. The engine's writers that run beside
	* the render before its shadow stage are done there. It fires once per frame-job update, on the host thread that ran the
	* last of those entries.
	*/
	using RenderSafeFn = void (*)(std::uint64_t a_round) noexcept;

	/** @brief Called at every barrier with its round (1, 2, ...). Set once, before the first frame jobs. */
	void SetRenderSafeCallback(RenderSafeFn a_fn) noexcept;

	/**
	* @brief List 1 ("Main update cells") rounds begun. Each frame-job update begins list 1 once, before Main::Update waits for
	* it (job event 1), so on the main thread after that wait this is the update's round. Any thread.
	*/
	std::uint64_t FrameRounds() noexcept;

	/** @brief Barriers fired. Equal to FrameRounds() once an update's barrier fired, or in an update with no frame jobs. Any thread. */
	std::uint64_t RenderSafeRounds() noexcept;

	/**
	 * @brief Whether this thread is in an engine job that this update's render-safe barrier still waits for. The frame's snapshot starts at
	 * the barrier, and with it all that the render and submission threads and the GPU wait for, so such a job must wait for none of them.
	 */
	bool BeforeRenderSafe() noexcept;

	/**
	 * @brief Test runner: a_fn runs once in the next engine job of list 4 that the render-safe barrier waits for, on the thread that runs
	 * the job. False when another is still waiting to run. Any thread.
	 */
	bool RunBeforeRenderSafe(std::function<void()> a_fn);

	/**
	* @brief Main thread, after Main::Update joined its frame jobs: fatal unless every list 1 round had its barrier. A frame-job
	* update whose barrier never fired would hold the copy group, and everything behind it, forever.
	*/
	void CheckBarriers();
}
