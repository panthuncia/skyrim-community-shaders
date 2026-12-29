#pragma once

#include <cstdint>
#include <string>
#include <vector>

/**
 * @brief Per-frame GPU times of the render graph's ranges on every queue, from OpenRenderGraph's pass timestamps: the samples of the
 * timestamp traces (GpuCountersTrace.h).
 *
 * While it collects, RenderGraphRuntime has the recordings kept across frames recorded again with timestamps (Ready), and reports each
 * epoch it submits and each it reads back. A frame is complete once all its epochs came back. One still incomplete kMaxLagFrames
 * frames later is dropped.
 *
 * Render thread only, apart from Collecting() and CurrentFrame() (any thread).
 */
namespace GpuCounters::Timestamps
{
	enum class Queue : std::uint8_t
	{
		Graphics,
		Compute,
		Copy,
	};

	struct Range
	{
		std::string name;
		Queue queue = Queue::Graphics;
		bool nested = false;    // a part of a pass, inside its range (GpuCounters::PushCommandBufferRange)
		bool replayed = false;  // from a recording kept across frames
		double us = 0.0;
		// Ticks compare within one queue, across its epochs.
		std::uint64_t beginTick = 0, endTick = 0;
		double usPerTick = 0.0;
	};

	struct Frame
	{
		std::uint64_t frame = 0;  // CurrentFrame() + 1 when its epochs were submitted
		std::uint32_t timedEpochs = 0;  // epochs that came back with timestamps
		std::vector<Range> ranges;      // in completion order
	};

	inline constexpr std::uint64_t kMaxLagFrames = 64;

	/// Whether a trace collects. Cheap.
	bool Collecting() noexcept;
	/// Frames presented so far.
	std::uint64_t CurrentFrame() noexcept;
	/// Render thread, from GpuCounters::OnPresentEnd.
	void OnPresentEnd(std::uint64_t a_presents);

	/// An epoch submitted in a_frame (non-zero), whose completion follows.
	void Submitted(std::uint64_t a_frame);
	/// An epoch of a_frame read back; a_ranges is empty when it carried no timestamps.
	void Completed(std::uint64_t a_frame, std::vector<Range> a_ranges);

	/// False without an active render graph.
	bool Start(std::string& a_error);
	/// The frames not taken are dropped.
	void Stop();
	/// Whether the kept recordings record timestamps.
	bool Ready();
	/// The frames completed since the last call, in frame order. a_dropped counts the incomplete ones given up.
	std::vector<Frame> TakeFrames(std::uint32_t& a_dropped);
}
