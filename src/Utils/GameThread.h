#pragma once

#include <functional>
#include <string_view>

/**
* @brief The one way CS writes engine and game state: a task handed to Queue or Write.
*
* The main thread may write directly only while no engine job runs beside it. From Main::Update's call of Main::DrawFrame to the
* frame-job wait, cell animations, Havok and other jobs do, and the simulation lane's tail can go on past that wait. The ImGui frame and the render thread are never safe.
* Writes from there are queued for the next main tick without a job beside it (MainTick::AddIdle).
* tools/check-engine-access.py finds writes that go around this.
*/
namespace GameThread
{
	/** @brief Main thread, at plugin load. Hooks the main tick; fatal when it cannot. */
	void Install();

	/** @brief What a write does, for the stall probe. Only a literal converts to it, as the text must outlive the queue. */
	struct WriteName
	{
		consteval WriteName(const char* a_text) :
			text(a_text) {}
		const char* text;
	};

	/**
	* @brief Any thread. Runs a_task at the next main tick, for writes made from the ImGui frame, the render side and the test runner.
	* Tasks run in order; what a task queues waits for the tick after.
	*/
	void Queue(WriteName a_what, std::function<void()> a_task);

	/** @brief Any thread. Runs a_task at once where CanWriteNow holds, else as Queue. For writes whose callers run on both sides. */
	void Write(WriteName a_what, std::function<void()> a_task);

	/** @brief Main thread, outside the render half: runs the queued tasks. For the main tick, and before the game frees the forms they may write to. */
	void RunQueued();

	/** @brief Whether game state may be written here and now: in a queued task, or on the main thread outside the ImGui frame, a BesideJobsScope and the lane's tail. */
	bool CanWriteNow() noexcept;

	/**
	* @brief Called first by setters of engine or game state. An unsafe write outside a queued task is logged once per a_what, and fatal
	* in test runs. Job threads are not checked: the engine's own calls reach setters there through CS's hooks.
	*/
	void ExpectWritable(std::string_view a_what);

	/** @brief Marks the ImGui frame on this thread: writes queue, and engine reads are not checked (Snapshot/EngineReads.h). Nests. */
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
