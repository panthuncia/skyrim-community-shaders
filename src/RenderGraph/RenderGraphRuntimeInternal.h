#pragma once

// RenderGraphRuntime's state (RenderGraphRuntime::Impl) and the helpers its files share. Only the RenderGraphRuntime*.cpp
// files include it. Each Impl member is defined in the file of its job: GPU timings in
// RenderGraphRuntimeTiming.cpp and labels in RenderGraphRuntimeEpochs.cpp.

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraphRuntime.h"

#include "Aftermath.h"
#include "EnginePorts/Targets/EngineTargets.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/RemoteControl/GpuCounters.h"
#include "Features/RemoteControl/GpuTimestamps.h"
#include "Globals.h"
#include "Profiler.h"
#include "RenderGraph/Backend.h"
#include "RenderGraph/BufferRefs.h"
#include "RenderGraph/BuildManager.h"
#include "RenderGraph/ExternalWork.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Recipe.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Frame/Transients.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GpuTimingSource.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ImageImport.h"
#include "RenderGraph/Mode.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/NativeInterop.h"
#include "RenderGraph/PipelineCache.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/Relocation/Holders.h"
#include "RenderGraph/UndeclaredAccess.h"
#include "State.h"
#include "Utils/SharedShaderStore.h"
#include "Utils/Switches.h"

#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Async/Retirement.h"
#include "RenderGraph/PipelineVersions.h"
#include "Utils/Align.h"
#include <ORGModuleServices/BackingPool.h>
#include <ORGModuleServices/PipelineRegistry.h>
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadService.h>
#include <Render/Runtime/OpenRenderGraphSettings.h>
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
#	include <ORGModuleServices/ShaderCompiler.h>
#endif
#include <Render/RenderGraph/RenderGraphTypes.h>
#include <Render/RenderGraph/RhiExecution.h>
#include <Resources/Mover.h>
#include <Resources/RangePool.h>
#include <Resources/Relocation.h>
#include <Resources/Resource.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>

#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include <fmt/ranges.h>

namespace RenderGraph::RuntimeDetail
{
	/**
	* @brief A graph fault ends the game. The engine's draws are withheld and nothing else draws the frame.
	*/
	[[noreturn]] void FaultIsFatal(std::string_view a_what);
}

// The runtime's members name it unqualified.
using RenderGraph::RuntimeDetail::FaultIsFatal;

struct RenderGraphRuntime::Impl
{
	// ReleaseAtFrameEnd's owners, from any thread.
	std::mutex frameEndLock;
	std::vector<std::shared_ptr<const void>> frameEndReleases;
	bool uploadQueueChecked = false;
	/**
	 * @brief Stops the game on a device without a queue of its own for uploads. DCLF builds its payload, view batches and frame values on
	 * that queue, and nothing else draws the world. Does nothing before the host has its uploader, which comes with its first graph.
	 */
	void CheckUploadQueue();
	// ReleaseAfterGpu: an owner is freed once every graph submission made before its release completes.
	// Work on the graphics queue that the host does not number must also finish before the owner goes.
	struct NativeRelease
	{
		std::uint64_t submissions = 0;
		rhi::QueueProgress queue{};
		std::shared_ptr<const void> owner;
	};
	std::deque<NativeRelease> nativeReleases;
	// Services the queue's head has waited for, to log a head that never goes.
	std::uint64_t nativeHeadWaits = 0;
	std::atomic<std::uint64_t> retiredSubmissions{ 0 };
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
	std::unique_ptr<org::services::ShaderCompiler> shaderCompiler;
#endif
	std::vector<std::function<void()>> presentWaits;  // WaitBeforePresent: the next present's, render owner only
	std::shared_ptr<rhi::DevicePtr> device = std::make_shared<rhi::DevicePtr>();
	// The kept recordings' timestamp mode chosen at startup, and whether the profiler's consumers have it per pass now
	// (FollowProfilerTimestamps). profilerIdleFrames counts frames since the profiler was last active.
	org::RecordingTimestampMode startupTimestampMode = org::RecordingTimestampMode::Off;
	bool timestampModeForced = false;  // CS_ORG_RECORDING_TIMESTAMPS was set: the profiler leaves the mode alone
	bool profilerTimestamps = false;
	std::uint32_t profilerIdleFrames = 0;
	// ORG's runtime on the device: outlives the host, goes before the device.
	std::shared_ptr<org::Runtime> graphRuntime;
	std::unique_ptr<org::GraphHost> host;
	// Closed after the host, since the host commits its moves, and before the runtime it allocates from.
	std::shared_ptr<org::RangePool> geometry;
	// The host's structural builds, off the render thread. Destroyed before the host, so its thread stops and its graphs drop first.
	std::unique_ptr<RenderGraph::BuildManager> builds;
	std::shared_ptr<rhi::TimelinePtr> frameWaitTimeline;  // FrameWaitTimeline
	std::uint64_t copiesBusyLogged = 0;                   // segments whose published copies were all busy, logged once each

	std::uint64_t submittedSegments = 0;  // since TakeSubmittedSegments

	// ORG's pass timestamps per segment. Each run's segment is kept by frame number until its timestamps return.
	static constexpr std::size_t kSegments = static_cast<std::size_t>(Segment::Count);
	// Indexed by host frame number. The ring holds far more runs than are ever in flight.
	static constexpr std::size_t kSegmentRing = 2048;
	static_assert(kSegmentRing >= 4 * (RenderGraphRuntime::kRunCapacity + kSegments));
	struct PassTime
	{
		double inclusiveMs = 0.0;
		double exclusiveMs = 0.0;
	};
	struct SegmentTime
	{
		std::map<std::string, PassTime> passes;
		double spanMs = 0.0;
		std::uint32_t epochs = 0;
	};
	// Written by the render thread, read when timestamps return, on the host's thread with async epochs.
	std::array<std::atomic<Segment>, kSegmentRing> frameSegments{};
	// The frame each host frame's epoch ran in while a timestamp trace collects. 0 when not collected.
	std::array<std::atomic<std::uint64_t>, kSegmentRing> frameTimestampFrames{};
	// How many submissions the host had made when each begin frame ended, by begin frame. Its GPU work is done once that many are
	// retired. Far more frames than ever run behind; one that is overwritten all the same is only seen done later.
	std::array<std::atomic<std::uint64_t>, 64> endedSubmissions{};
	std::atomic<std::uint64_t> endedFrame{ 0 };
	// The render frame (State::frameCount) each host frame was submitted in: the profiler adds its pass times to that frame.
	std::array<std::atomic<std::uint64_t>, kSegmentRing> frameRenderFrames{};
	// Pacing measurement: how far Begin ran ahead of the GPU.
	std::array<std::uint64_t, 10> aheadCounts{};
	std::uint64_t aheadPeak = 0, aheadPeakSession = 0, aheadFrames = 0;
	std::array<SegmentTime, kSegments> segmentTimes{};
	// Per segment, each profiler name its epochs reported and how many completions since left it out. The host reports an epoch once
	// per queue, and a segment can run several epochs a frame with different passes (Interface, ImageSpace, EngineDraws), so a pass
	// counts as stopped only after kStoppedEpochs of them. It is then marked skipped, so its row reads 0 rather than its last time
	// until it retires.
	static constexpr std::uint32_t kStoppedEpochs = 32;
	static constexpr std::uint32_t kForgottenEpochs = 512;
	std::array<std::unordered_map<std::string, std::uint32_t>, kSegments> profiledPasses{};
	std::uint32_t timedEpochs = 0;
	std::uint32_t completedFrames = 0;     // callbacks, timed or not: tells "no readback" from "no timestamps"
	std::atomic<double> msPerTick{ 0.0 };  // the last completed epoch's

	// The diagnostic capture's timing (BeginCaptureTiming). captureTiming is read on the host's thread, the rest is the render thread's.
	std::atomic<bool> captureTiming{ false };
	std::uint64_t captureFromRenderFrame = 0;  // epochs submitted after this render frame count toward readiness
	std::vector<bool> captureReadySegments;    // by segment: a timed epoch submitted after the switch has completed
	std::vector<RenderGraphRuntime::CapturedEpoch> capturedEpochs;
	static constexpr std::size_t kMaxCapturedEpochs = 1u << 16;  // between two takes; the rest are dropped

	// One epoch's pass timings. With async epochs the host's thread reads them and hands batches to the render thread
	// through completedInbox, publishing only once the previous batch was taken.
	struct CompletedPass
	{
		std::string name;
		double inclusiveMs = 0.0;
		double exclusiveMs = 0.0;
		double beginMs = 0.0;
	};
	struct CompletedEpoch
	{
		std::size_t segment = kSegments;
		double spanMs = 0.0;
		bool timed = false;
		std::vector<CompletedPass> passes;
		// Passes on the compute queue: their ticks are that queue's, so they stay out of the graphics queue's exclusive times.
		std::vector<CompletedPass> otherQueuePasses;
		// While a capture times epochs: the ranges passes timed inside themselves, and the barrier batches, on the graphics queue.
		std::vector<CompletedPass> subPasses, barriers;
		// While a timestamp trace collects: the frame the epoch ran in, and every range it timed (passes and barrier batches).
		std::uint64_t timestampFrame = 0;
		std::vector<GpuCounters::Timestamps::Range> ranges;
		// The render frame the epoch was submitted in.
		std::uint64_t renderFrame = 0;
	};
	std::vector<CompletedEpoch> hostPending;  // the host's thread only
	std::atomic<std::shared_ptr<std::vector<CompletedEpoch>>> completedInbox;
	// Set after a batch is published to completedInbox: TakeCompletedEpochs, called at every epoch, looks at the inbox (an
	// atomic shared_ptr, which takes a lock) only then.
	std::atomic<bool> completedPublished{ false };

	void Aggregate(CompletedEpoch& a_epoch);

	// Render thread: keeps a_epoch for the diagnostic capture and notes its segment ready (BeginCaptureTiming).
	void Capture(const CompletedEpoch& a_epoch);

	// Render thread: the timings the host's thread has read back since the last call.
	void TakeCompletedEpochs();

	void OnCompletedFrame(std::uint64_t a_frameNumber, const org::runtime::IStatisticsService& a_stats);

	void ReadCompletedEpoch(std::uint64_t a_frameNumber, const org::runtime::IStatisticsService& a_stats, CompletedEpoch& a_out);

	static constexpr double kProfilerMinPassMs = 0.003;

	/** @brief Render owner, before the frame clock leaves a_frame: every submission so far belongs to it or an earlier frame. */
	void NoteFrameEnded(std::uint64_t a_frame);

	/** @brief Any thread. Moves the frame clock's gpuCompleted to the newest ended frame whose submissions have all retired. */
	void AdvanceGpuCompleted();

	// "<Feature>::<segment> / <pass>" so the profiler groups passes by feature, and the menu's feature cost chip finds them. An
	// anchor's or stage's pass goes under the feature its client belongs to. These are an epoch's only timings, since a D3D11
	// timer around ExecuteEpoch would also count queue idle time.
	static std::string ProfilerName(Segment a_segment, const std::string& a_pass);

	// Render thread, for the epoch a host frame runs: its segment, and while a timestamp trace collects, the frame it runs in.
	void MarkEpoch(std::uint64_t a_hostFrame, Segment a_segment);

	static const char* SegmentLabel(Segment a_segment);

	// Named after the segment's feature so the GPU idle trace sums it under that feature.
	static const char* InputsLabel(Segment a_segment);
};
