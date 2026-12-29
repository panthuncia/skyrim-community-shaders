#pragma once

#include <functional>
#include <string_view>

/**
* @brief A main-thread point once per frame, after JobListManager's frame-job wait in Main::Update (SE 34554, AE 35409), when the engine is
* back to one thread. SKSE's AddTask can run on job threads, so use this when code must run on the main thread. All of it is main thread.
*/
namespace RenderGraph::Engine::MainTick
{
	/** @brief At plugin load. Callbacks run in the order added and must not call Add. False, logged, when the hook could not be installed. */
	bool Add(std::string_view a_name, std::function<void()> a_callback);

	/** @brief Runs before every callback added with Add, in the order added. */
	bool AddFirst(std::string_view a_name, std::function<void()> a_callback);

	/**
	* @brief Add, but a_callback is skipped at a tick where engine frame jobs still run beside the main thread (the simulation lane's
	* overlapped tail). For callbacks that change engine state or let engine objects go. After kIdleStarvedMs the tick waits for the jobs.
	*/
	bool AddIdle(std::string_view a_name, std::function<void()> a_callback);

	/** @brief Replaces the frame-job wait when it returns true. */
	using WaitHook = bool (*)();
	/** @brief Whether engine frame jobs still run beside the main thread. */
	using BusyTest = bool (*)();
	/** @brief Ends the engine frame jobs beside the main thread: at once when they are done, or by waiting when a_wait. True when none run after it. */
	using IdleJoin = bool (*)(bool a_wait);

	/**
	* @brief Bounds how late queued engine writes and released engine objects can be, and orders nothing: most tails end by themselves long
	* before it, so the wait is rare.
	*/
	inline constexpr int kIdleStarvedMs = 100;

	/** @brief The simulation lane's hooks (Simulation/Lane/Lane.cpp). At plugin load. */
	void SetWaitHook(WaitHook a_hook, BusyTest a_busy, IdleJoin a_join);

	/**
	* @brief Runs the idle callbacks now and skips them at this update's tick. The simulation lane calls it at a pass's start, after it joined
	* the last step's tail and before the frame jobs start. Otherwise every tick of a lane that steps each pass has a fresh tail beside it,
	* and the idle callbacks would wait for one every kIdleStarvedMs.
	*/
	void RunIdle();

	/** @brief The engine's own frame-job wait, without the callbacks. */
	void WaitForFrameJobsOriginal();
}
