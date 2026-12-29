#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace org::services
{
	class RetirementClock;
}

namespace RenderGraph::Frame::Retirement
{
	/**
	 * @brief The one retirement clock, which every pooled lease is bound against. It follows the graph host's retired callback and a CPU
	 * pipeline's per-frame timeline. A point counts both when taken and retires once both have passed it; point 0 means nothing.
	 * Never use host frame numbers: an async epoch's ticket is numbered when prepared, not when submitted.
	 */
	const std::shared_ptr<org::services::RetirementClock>& Clock();

	/** @brief The point that retires once everything submitted so far is done, or 0 without a graph host. A frame takes it after its last
	*  submission. Submitting thread. */
	std::uint64_t SubmittedPoint();

	/** @brief The graph host's retired callback: every submission up to a_submissions is complete. Any thread. */
	void NoteGraphSubmissionsRetired(std::uint64_t a_submissions);

	/** @brief a_wake runs at each retired callback, on its thread, which every submission's completion passes through: it may only wake a lane.
	*  One wake a process: another one is fatal, the same one again is not. */
	void SetRetiredWake(void (*a_wake)());

	/** @brief The CPU pipeline's frame timeline, made once, and each frame's signal. Render thread. */
	void SetCpuFrameTimeline(std::shared_ptr<rhi::TimelinePtr> a_timeline);
	void NoteCpuFrameSignalled(std::uint64_t a_value);
	/** @brief At a CPU frame's start, with the signal its end will queue: every point taken until then includes it. Render thread. */
	void NoteCpuFrameOpened(std::uint64_t a_value);

	/** @brief Advances the clock. One call runs at a time; others return at once and the next run catches up. Any thread. */
	void Poll();
}
