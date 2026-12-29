#pragma once

// What the RenderGraphRuntime*.cpp files share. Only they include it.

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
#include "RenderGraph/FrameAnchorsHost.h"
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
	/** @brief Ends the game: nothing else draws the frame. */
	[[noreturn]] void FaultIsFatal(std::string_view a_what);
}

using RenderGraph::RuntimeDetail::FaultIsFatal;

struct RenderGraphRuntime::Impl
{
	// ReleaseAtFrameEnd's owners, from any thread.
	std::mutex frameEndLock;
	std::vector<std::shared_ptr<const void>> frameEndReleases;
	bool uploadQueueChecked = false;
	/** @brief Fatal on a device without an upload queue of its own, which DCLF needs. Does nothing before the host's first graph. */
	void CheckUploadQueue();
	// ReleaseAfterGpu's owners. Each waits for the graph submissions made before its release, and for the graphics queue's other work.
	struct NativeRelease
	{
		std::uint64_t submissions = 0;
		rhi::QueueProgress queue{};
		std::shared_ptr<const void> owner;
	};
	std::deque<NativeRelease> nativeReleases;
	// How often the queue's head has waited, to log one that never goes.
	std::uint64_t nativeHeadWaits = 0;
	std::atomic<std::uint64_t> retiredSubmissions{ 0 };
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
	std::unique_ptr<org::services::ShaderCompiler> shaderCompiler;
#endif
	std::vector<std::function<void()>> presentWaits;  // render owner only
	std::shared_ptr<rhi::DevicePtr> device = std::make_shared<rhi::DevicePtr>();
	// The kept recordings' timestamp mode at startup, and whether the profiler has it per pass now (FollowProfilerTimestamps).
	org::RecordingTimestampMode startupTimestampMode = org::RecordingTimestampMode::Off;
	bool timestampModeForced = false;  // by CS_ORG_RECORDING_TIMESTAMPS: the profiler leaves the mode alone
	bool profilerTimestamps = false;
	std::uint32_t profilerIdleFrames = 0;
	// Outlives the host, and goes before the device.
	std::shared_ptr<org::Runtime> graphRuntime;
	std::unique_ptr<org::GraphHost> host;
	// Goes after the host, which commits its moves, and before the runtime it allocates from.
	std::shared_ptr<org::RangePool> geometry;
	// Goes before the host, so that its thread stops and its graphs drop first.
	std::unique_ptr<RenderGraph::BuildManager> builds;
	std::shared_ptr<rhi::TimelinePtr> frameWaitTimeline;
	std::uint64_t copiesBusyLogged = 0;  // segments whose published copies were all busy, logged once each

	std::uint64_t submittedSegments = 0;

	// ORG's pass timestamps per segment.
	static constexpr std::size_t kSegments = static_cast<std::size_t>(Segment::Count);
	// Indexed by host frame number. Holds far more runs than are ever in flight.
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
	// Written by the render thread, read on the host's thread when timestamps return.
	std::array<std::atomic<Segment>, kSegmentRing> frameSegments{};
	// The frame each host frame's epoch ran in while a timestamp trace collects, else 0.
	std::array<std::atomic<std::uint64_t>, kSegmentRing> frameTimestampFrames{};
	// How many submissions the host had made when each begin frame ended. Its GPU work is done once that many are retired. Overwriting
	// an entry too early would only delay that.
	std::array<std::atomic<std::uint64_t>, 64> endedSubmissions{};
	std::atomic<std::uint64_t> endedFrame{ 0 };
	// The State::frameCount of each host frame's submission, where the profiler adds its pass times.
	std::array<std::atomic<std::uint64_t>, kSegmentRing> frameRenderFrames{};
	// How far Begin ran ahead of the GPU.
	std::array<std::uint64_t, 10> aheadCounts{};
	std::uint64_t aheadPeak = 0, aheadPeakSession = 0, aheadFrames = 0;
	std::array<SegmentTime, kSegments> segmentTimes{};
	// How many completions since have left out each profiler name of a segment. A segment can run several epochs a frame with different
	// passes, so a pass counts as stopped only after kStoppedEpochs. Its row then reads 0 until it retires.
	static constexpr std::uint32_t kStoppedEpochs = 32;
	static constexpr std::uint32_t kForgottenEpochs = 512;
	std::array<std::unordered_map<std::string, std::uint32_t>, kSegments> profiledPasses{};
	std::uint32_t timedEpochs = 0;
	std::uint32_t completedFrames = 0;  // timed or not: tells "no readback" from "no timestamps"
	std::atomic<double> msPerTick{ 0.0 };

	// For BeginCaptureTiming. captureTiming is read on the host's thread, the rest on the render thread.
	std::atomic<bool> captureTiming{ false };
	std::uint64_t captureFromRenderFrame = 0;  // epochs submitted after it count toward readiness
	std::vector<bool> captureReadySegments;    // a timed epoch submitted after the switch has completed
	std::vector<RenderGraphRuntime::CapturedEpoch> capturedEpochs;
	static constexpr std::size_t kMaxCapturedEpochs = 1u << 16;  // between two takes; the rest are dropped

	// One epoch's pass timings. The host's thread hands batches to the render thread through completedInbox, one at a time.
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
		// With the compute queue's ticks, so they stay out of the graphics queue's exclusive times.
		std::vector<CompletedPass> otherQueuePasses;
		// While a capture times epochs: ranges inside passes, and barrier batches.
		std::vector<CompletedPass> subPasses, barriers;
		// While a timestamp trace collects: the epoch's frame and every range it timed.
		std::uint64_t timestampFrame = 0;
		std::vector<GpuCounters::Timestamps::Range> ranges;
		std::uint64_t renderFrame = 0;
	};
	std::vector<CompletedEpoch> hostPending;  // the host's thread only
	std::atomic<std::shared_ptr<std::vector<CompletedEpoch>>> completedInbox;
	// Set after a batch is published, since reading the inbox (an atomic shared_ptr) takes a lock.
	std::atomic<bool> completedPublished{ false };

	void Aggregate(CompletedEpoch& a_epoch);

	// Render thread.
	void Capture(const CompletedEpoch& a_epoch);

	// Render thread.
	void TakeCompletedEpochs();

	void OnCompletedFrame(std::uint64_t a_frameNumber, const org::runtime::IStatisticsService& a_stats);

	void ReadCompletedEpoch(std::uint64_t a_frameNumber, const org::runtime::IStatisticsService& a_stats, CompletedEpoch& a_out);

	static constexpr double kProfilerMinPassMs = 0.003;

	/** @brief Render owner, before the frame clock leaves a_frame. */
	void NoteFrameEnded(std::uint64_t a_frame);

	/** @brief Any thread. Moves the frame clock's gpuCompleted to the newest ended frame whose submissions have all retired. */
	void AdvanceGpuCompleted();

	// "<Feature>::<segment> / <pass>", under the feature the pass's client belongs to. The profiler and the menu's cost chip group by it.
	static std::string ProfilerName(Segment a_segment, const std::string& a_pass);

	// Render thread. Notes which segment and frame a host frame runs.
	void MarkEpoch(std::uint64_t a_hostFrame, Segment a_segment);

	static const char* SegmentLabel(Segment a_segment);

	// Named after the segment's feature, so that the GPU idle trace sums it there.
	static const char* InputsLabel(Segment a_segment);
};
