#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include <tsf/tsf_engine.h>

// What CS needs from Skyrim's job lists, which SSETaskSchedulingFramework runs as tasks on the scheduler's host threads: an observer that
// makes the render-safe barrier, traces the lists for the diagnostic capture and checks the stall probe's frame-job thunks. The framework
// checks every list round against the engine's own bookkeeping, and a mismatch is fatal.

namespace Scheduling::EngineJobs
{
	/** @brief Main thread, at kPostLoad after the election, before Main's init makes the JobThreads, so every list is seen from its first Begin. */
	void Attach(const TSF_EngineJobsApi& a_api);

	/** @brief Main thread, at kDataLoaded. Finds the lists the render-safe barrier needs. Fatal when they are not as expected. */
	void OnDataLoaded(const TSF_EngineJobsApi& a_api);

	/** @brief Whether the calling thread runs a job list's entries now: a host thread, or a list's Begin thread. Any thread. */
	bool InJob() noexcept;

	/** @brief Whether the job lists run as tasks. Any thread. */
	bool Installed() noexcept;

	/** @brief For EngineTrace's rows. Any thread. */
	const char* ListName(std::uint32_t a_list) noexcept;

	/** @brief The function behind a stall probe's frame-job thunk; any other address as it is. Any thread. */
	std::uintptr_t EngineFunction(std::uintptr_t a_function) noexcept;

	inline constexpr std::size_t kMaxWatchedJobs = 64;

	/**
	* @brief a_calls counts the calls the stall probe's thunk made, and the dispatch hook counts the jobs it sees run through it. OnUpdateEnd
	* compares the two. a_name lives as long as the process. Main thread, at an update's end.
	*/
	void WatchFrameJob(std::uintptr_t a_thunk, std::uintptr_t a_original, const std::atomic<std::uint64_t>* a_calls, const char* a_name);

	/** @brief Main thread, at Main::Update's return. Fatal when a watched job's counts differ. */
	void OnUpdateEnd();

	/**
	* @brief The render-safe barrier: the point in list 4's ("Main render scene") round where every entry before "Wait For Shadow Culling" has
	* run. List 3 (movement, animation, ragdolls) is done before list 4 begins, so the engine's writers beside the render are done there. It
	* fires once per frame-job update, on the host thread that ran the last of those entries.
	*/
	using RenderSafeFn = void (*)(std::uint64_t a_round) noexcept;

	/** @brief Set once, before the first frame jobs. */
	void SetRenderSafeCallback(RenderSafeFn a_fn) noexcept;

	/**
	* @brief List 1 ("Main update cells") rounds begun, one per frame-job update. On the main thread after Main::Update's wait for it (job
	* event 1) this is the update's round. Any thread.
	*/
	std::uint64_t FrameRounds() noexcept;

	/** @brief Barriers fired. Equal to FrameRounds() once an update's barrier fired. Any thread. */
	std::uint64_t RenderSafeRounds() noexcept;

	/**
	 * @brief Whether this thread is in an engine job that this update's barrier still waits for. The frame's snapshot starts at the barrier,
	 * so such a job must not wait for the render or submission threads or the GPU.
	 */
	bool BeforeRenderSafe() noexcept;

	/** @brief Test runner: a_fn runs once in the next engine job the barrier waits for. False when another is still waiting. Any thread. */
	bool RunBeforeRenderSafe(std::function<void()> a_fn);

	/**
	* @brief Main thread, after Main::Update joined its frame jobs. Fatal unless every list 1 round had its barrier: a missed one would hold
	* the copy group, and everything behind it, forever.
	*/
	void CheckBarriers();
}
