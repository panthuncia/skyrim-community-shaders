#pragma once

#include "Utils/GameWrites.h"

#include <cstdint>
#include <functional>
#include <string_view>

/**
* @brief The one way CS writes engine and game state: a catalogued GameWrite handed to Write.
*
* The main thread may write directly only outside Main::Update's render half. From its call of Main::DrawFrame to the frame-job wait,
* cell animations, Havok and other jobs run beside it, and a write would race them. The ImGui frame and the render thread are never safe.
* Writes from there are queued for the main tick, which comes after the frame-job wait and before the next sky and game update.
*/
namespace GameThread
{
	/** @brief Main thread, at plugin load. Hooks the main tick; fatal when it cannot. */
	void Install();

	/** @brief Any thread. Runs or queues a_task as a_write's row says. Queued tasks run in order; what a task queues waits for the next tick. */
	void Write(GameWrite a_write, std::function<void()> a_task);

	/** @brief Main thread, outside the render half: runs the queued tasks. For the main tick, and before the game frees the forms they may write to. */
	void RunQueued();

	/** @brief Whether this thread is running a queued task now. */
	bool InTask() noexcept;

	/** @brief Whether game state may be written here and now: in a queued task, or on the main thread outside the ImGui frame and a BesideJobsScope. */
	bool CanWriteNow() noexcept;

	/**
	* @brief Called first by setters of engine or game state. An unsafe write outside a queued task is logged once per a_what, counted in the
	* test report, and fatal in test runs. Job threads are not checked: the engine's own calls reach setters there through CS's hooks.
	*/
	void ExpectWritable(std::string_view a_what);

	/** @brief How many writes ExpectWritable caught so far. */
	std::uint64_t UnsafeWrites() noexcept;

	/** @brief Marks the ImGui frame on this thread: writes queue, and the live-read detector counts engine reads as the UI's. Nests. */
	class UiFrameScope
	{
	public:
		UiFrameScope() noexcept;
		~UiFrameScope();
		UiFrameScope(const UiFrameScope&) = delete;
		UiFrameScope& operator=(const UiFrameScope&) = delete;
	};

	/**
	* @brief Marks main-thread code that the frame's jobs may run beside, so writes queue: Main::Update's render half, every Present, and the
	* test runner's steps, which can run beside the simulation lane's tail. Nests.
	*/
	class BesideJobsScope
	{
	public:
		BesideJobsScope() noexcept;
		~BesideJobsScope();
		BesideJobsScope(const BesideJobsScope&) = delete;
		BesideJobsScope& operator=(const BesideJobsScope&) = delete;
	};

	bool InUiFrame() noexcept;
}
