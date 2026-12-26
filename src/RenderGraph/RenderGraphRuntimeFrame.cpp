// RenderGraphRuntime's frame boundaries: frame pacing, Renderer::Begin, the seal after a present, the submission thread's
// queue, and owners released once the GPU's work is done.
// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/Frame/RevisionRecordings.h"
#include "RenderGraphRuntimeInternal.h"
#include "ScheduleWindow.h"
#include "StallProbe.h"
#include "Vram/BlockTrim.h"
#include "Vram/Target.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Capture/CommandLog.h>
#include <Render/FrameArena.h>
#include <Render/RenderGraph/RenderGraphTypes.h>
#include <Render/Runtime/IStatisticsService.h>
#include <Render/Runtime/IUploadService.h>

std::shared_ptr<rhi::TimelinePtr> RenderGraphRuntime::FrameWaitTimeline() const
{
	return IsActive() ? impl->frameWaitTimeline : nullptr;
}

std::shared_ptr<const void> RenderGraphRuntime::DeviceOwner() const
{
	return IsActive() ? impl->device : std::shared_ptr<const void>{};
}

void RenderGraphRuntime::ServiceFrameEnd()
{
	ServicePipelineReload();
	ServiceReleases();
	RenderGraph::Engine::Tripwire::ServiceRetired();
	// Epoch failures go to their owners at the next adoption point (Frame::Driver::OnBegin), not here.
}

void RenderGraphRuntime::OnRendererBegin()
{
	auto& runtime = Get();
	const bool owner = FrameAnchors::IsRenderOwner();
	if (owner && runtime.impl && runtime.impl->host)
		runtime.impl->NoteFrameEnded(RenderGraph::FrameClock::BeginFrame());
	const auto frame = RenderGraph::FrameClock::clock.Begin();
	if (owner)
		runtime.NoteFrameBegin(frame);
}

void RenderGraphRuntime::Impl::NoteFrameEnded(std::uint64_t a_frame)
{
	const std::uint64_t submissions = host->SubmissionsMade();
	// Frames that another thread began have no entry yet.
	for (auto frame = endedFrame.load(std::memory_order_relaxed) + 1; frame <= a_frame; ++frame)
		endedSubmissions[frame % endedSubmissions.size()].store(submissions, std::memory_order_relaxed);
	endedFrame.store(a_frame, std::memory_order_release);
	// They may have retired already, and an idle host reports nothing more.
	AdvanceGpuCompleted();
}

void RenderGraphRuntime::Impl::AdvanceGpuCompleted()
{
	const std::uint64_t ended = endedFrame.load(std::memory_order_acquire);
	const std::uint64_t retired = retiredSubmissions.load(std::memory_order_acquire);
	auto frame = RenderGraph::FrameClock::GpuCompleted();
	while (frame < ended && endedSubmissions[(frame + 1) % endedSubmissions.size()].load(std::memory_order_relaxed) <= retired)
		++frame;
	RenderGraphRuntime::NoteGpuCompleted(frame);
}

void RenderGraphRuntime::NoteGpuCompleted(std::uint64_t a_frame)
{
	RenderGraph::FrameClock::clock.NoteGpuCompleted(a_frame);
}

namespace
{
	/**
	 * @brief Times the kept recordings per pass while the profiler has a consumer (the performance overlay, DevBench, a test), a
	 * diagnostic capture times epochs (BeginCaptureTiming) or a timestamp trace collects them. Most epochs are kept recordings, and
	 * those record timestamps only in that mode, so without it the overlay listed no render graph pass. Back to the startup mode
	 * once all have been idle a while. A switch builds nothing: the stages and the scene revision record again, and the frames run
	 * the recordings they have until then. A capture and a trace override CS_ORG_RECORDING_TIMESTAMPS;
	 * the profiler does not.
	 */
	/**
	 * @brief Sets the kept recordings' timestamp mode, and keeps ORG's shared pass-timing pools only while some mode is on.
	 * Those pools hold two queries per pass per run lease (about 800k), and while the mode is Off nothing reads them.
	 */
	template <class State>
	void SetTimestampMode(State& a_state, org::RecordingTimestampMode a_mode)
	{
		if (a_state.graphRuntime)
			if (const auto& statistics = a_state.graphRuntime->Statistics())
				statistics->SetSharedTimestamps(a_mode != org::RecordingTimestampMode::Off);
		a_state.host->SetRecordingTimestampMode(a_mode, org::RecordingTimestampSwitch::RecordAgain);
	}

	template <class State>
	void FollowProfilerTimestamps(State& a_state)
	{
		if (!a_state.host)
			return;
		const bool capture = a_state.captureTiming.load(std::memory_order_relaxed);
		const bool profiler = !a_state.timestampModeForced && globals::profiler && globals::profiler->IsActive();
		const bool trace = GpuCounters::Timestamps::Collecting();
		const bool wanted = capture || trace || profiler;
		if (!wanted && !a_state.profilerTimestamps)
			return;
		constexpr std::uint32_t kIdleFrames = 300;
		if (wanted) {
			a_state.profilerIdleFrames = 0;
			if (!a_state.profilerTimestamps) {
				a_state.profilerTimestamps = true;
				SetTimestampMode(a_state, org::RecordingTimestampMode::Passes);
				logger::info("[ORG] {}: the kept recordings record a timestamp per pass", capture ? "a diagnostic capture times epochs" :
																						  trace   ? "a timestamp trace collects them" :
																									"the profiler is in use");
				// Only epochs submitted from here count toward the capture's readiness.
				if (capture && globals::state)
					a_state.captureFromRenderFrame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
			}
			return;
		}
		if (++a_state.profilerIdleFrames > kIdleFrames) {
			a_state.profilerTimestamps = false;
			SetTimestampMode(a_state, a_state.startupTimestampMode);
			logger::info("[ORG] the profiler, the diagnostic capture and the traces are idle: the kept recordings' timestamps go back to the startup mode");
		}
	}
}

void RenderGraphRuntime::NoteFrameBegin(std::uint64_t a_frame)
{
	if (!impl)
		return;
	auto& state = *impl;
	// The deleter takes the frame's posts in one pass.
	if (state.graphRuntime)
		state.graphRuntime->WakeDeleter();
	RenderGraph::PipelineCache::Tick(state.device);
	FollowProfilerTimestamps(state);
	const auto completed = RenderGraph::FrameClock::GpuCompleted();
	if (!completed)
		return;
	const auto ahead = a_frame > completed ? a_frame - completed : 0;
	++state.aheadCounts[(std::min<std::uint64_t>)(ahead, state.aheadCounts.size() - 1)];
	state.aheadPeak = (std::max)(state.aheadPeak, ahead);
	state.aheadPeakSession = (std::max)(state.aheadPeakSession, ahead);
	if (++state.aheadFrames < 600)
		return;
	std::string counts;
	for (std::size_t i = 0; i < state.aheadCounts.size(); ++i)
		if (state.aheadCounts[i])
			counts += fmt::format("{}{}{}: {}", counts.empty() ? "" : ", ", i, i + 1 == state.aheadCounts.size() ? "+" : "", state.aheadCounts[i]);
	logger::info(
		"[ORG] pacing: Begin ahead of the GPU's last completed frame, last {} frames: peak {} frames (session {}), by distance {}; published copies "
		"per frame slot {}",
		state.aheadFrames, state.aheadPeak, state.aheadPeakSession, counts, kGameFramesInFlight);
	state.aheadCounts.fill(0);
	state.aheadPeak = 0;
	state.aheadFrames = 0;
}

namespace
{
	/**
	* @brief The relocation mover (org::relocation::Mover). Its worker prepares moves out of the sparsest blocks, and each frame's
	* relocation commit queues the copies of up to 32 MB and 64 of them, which a later commit switches. Render owner.
	* - The shared blocks and those of the textures loaded from files (org::MemoryGroup::StaticTextures): textures that are
	*   only read, while video memory use is over the shared target (Vram/Target.h). A shared block with a buffer or a written texture in it never empties, so there is little to gain from
	*   moving textures while there is room. CS_ORG_DEFRAG=1 compacts them always, 0 never.
	* - The spill pool, whose texture streaming windows move by re-version. It is the pool's only compaction.
	*/
	void StartMover()
	{
		static const bool always = Switches::On("CS_ORG_DEFRAG"), never = Switches::Off("CS_ORG_DEFRAG");
		auto& mover = org::relocation::Mover::Get();
		const bool shared = !never && (always || Vram::Target().Over());
		if (mover.Running()) {
			mover.SetSharedOn(shared);
			return;
		}
		org::relocation::MoverSettings settings{};
		settings.shared.on = shared;
		settings.spill.on = true;
		// Textures only: after a buffer move DCLF's scene set does not take the new device addresses before its frames draw
		// (native Vulkan stops on an uncovered epoch, "addresses current false"), so buffers stay where they are.
		settings.shared.moveBuffers = settings.spill.moveBuffers = false;
		mover.Start(settings);
	}

	/** @brief The host's seal. With the stall probe on, what it and its relocation commit cost goes to the render's record. Render owner. */
	void SealHost(org::GraphHost& a_host)
	{
		if (!StallProbe::On()) {
			a_host.SealSubmitted();
			return;
		}
		static const bool named = [&] {
			if (a_host.SubmissionThreadOn())
				a_host.EnqueueOnSubmitThread([] { StallProbe::OnSubmitThread(); });
			return true;
		}();
		(void)named;
		const auto start = std::chrono::steady_clock::now();
		a_host.SealSubmitted();
		StallProbe::RelocationCommit commit;
		commit.sealUs = std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - start).count();
		const auto timings = org::relocation::Service::Get().TakeCommitTimings();
		// One commit's figures, so each part's average is its time.
		const auto us = [](const auto& a_part) { return static_cast<float>(a_part.average * 1000.0); };
		commit.commitUs = us(timings.total);
		commit.pollUs = us(timings.poll);
		commit.waitUs = us(timings.wait);
		commit.queueUs = us(timings.queue);
		commit.switchUs = us(timings.change);
		commit.submitUs = us(timings.submit);
		commit.queued = static_cast<std::uint32_t>(timings.queued);
		commit.switched = static_cast<std::uint32_t>(timings.switched);
		commit.waits = static_cast<std::uint32_t>(timings.waits);
		StallProbe::OnRelocations(commit);
	}
}

void RenderGraphRuntime::SealPresented()
{
	// Before the seal.
	FrameAnchors::BeforeGpuWork("the frame's end");
	// What a site latches from here on goes to the next present.
	RenderGraph::FrameClock::clock.SealPresent();
	if (impl && impl->host) {
		SealHost(*impl->host);
		// The holders of moved buffers' device addresses follow the commit before anything is made for the next frame.
		RenderGraph::Relocation::FollowBufferMoves();
		RenderGraphSchedule::Service();
	}
	// After the seal's relocation commit: native records follow what moved, and the mover runs.
	if (impl && impl->host && FrameAnchors::IsRenderOwner()) {
		RenderGraph::Engine::Native::FollowRelocations();
		FrameAnchors::DropSupersededRecordings();
		static const std::uint64_t stressFrames = Switches::Number("ORG_RELOCATION_STRESS_FRAMES");
		static std::uint64_t sealed = 0;
		if (stressFrames && ++sealed == stressFrames) {
			logger::info("[ORG] relocation: the stress switch stops after {} frames", stressFrames);
			org::relocation::Service::Get().SetStress(0);
		}
		StartMover();
		// Short of memory, the frame placement closes its gaps without waiting for quiet.
		impl->host->SetFramePlacementMemoryShort(Vram::Target().Over());
	}
	// Empty allocator blocks go back to the driver over the video memory target.
	if (impl && impl->host && FrameAnchors::IsRenderOwner())
		Vram::BlockTrim::AtFrameEnd();
	// Every stage committed and the present sent the frame's work on, so this release is outside every stage window. The list of releases
	// is the render owner's.
	if (impl && FrameAnchors::IsRenderOwner()) {
		auto released = std::make_shared<std::vector<std::shared_ptr<const void>>>();
		{
			const std::lock_guard lock(impl->frameEndLock);
			released->swap(impl->frameEndReleases);
		}
		if (!released->empty())
			ReleaseAfterGpu(std::move(released));
	}
	// Logs the host's runs in flight every 600 presents, so a run that never retires shows early.
	if (impl && impl->host) {
		static std::uint64_t s_presents = 0;
		// Once: what DCLF's frame values need (FrameValues::Available), the frame-wait timeline and a streaming queue of the uploader's own.
		if (s_presents == 0) {
			const auto uploads = impl->host->RetainUploads();
			const bool dedicated = uploads && uploads->HasDedicatedStreamingQueue();
			logger::info("[ORG native] frame values: frame-wait timeline {}, the uploader's own streaming queue {}", impl->frameWaitTimeline != nullptr, dedicated);
			// DCLF's payload, view batches and frame values are built on the uploader's own queue. Without one DCLF never draws, and
			// nothing else draws the world.
			if (!dedicated || !impl->frameWaitTimeline) {
				logger::error(
					"[ORG native] the uploader has no queue of its own or there is no frame-wait timeline: Drawcall Limit Fix cannot draw, "
					"so the world stays empty. The device's queue families are in the CreateVulkanDevice lines above");
				RenderGraph::Frame::Driver::RaiseViolationWarning("no upload queue for Drawcall Limit Fix");
			}
		}
		if (++s_presents % 600 == 0) {
			logger::info("[ORG native] host state after {} presents: {}", s_presents, impl->host->DescribeAsyncState());
			const auto logs = org::capture::Statistics();
			logger::info("[ORG native] recording logs: {} kept, {} KB; made {} of {} KB in all, {} over the limit", logs.logs, logs.bytes / 1024, logs.made,
				logs.madeWords * 4 / 1024, logs.cut);
		}
	}
	// The build point for frames DCLF does not run. Render owner only, since a loading screen's thread presents too.
	// DCLF's finished builds are staged here like at any poll. They attach with a snapshot at a Begin.
	if (impl && impl->builds && IsActive() && FrameAnchors::IsRenderOwner()) {
		if (buildPoints == buildPointsAtSeal)
			++buildPoints;
		(void)GuardedBuild([&] { return impl->builds->Poll("frame end"); });
		buildPointsAtSeal = buildPoints;
		impl->builds->NoteFrameEnd();
	}
}

void RenderGraphRuntime::DrainSubmissions(const char* a_why, bool a_anyThread)
{
	if (!impl || !impl->host || !impl->host->SubmissionThreadOn())
		return;
	if (!a_anyThread && !FrameAnchors::IsRenderOwner())
		return;
	impl->host->DrainSubmissions(a_why);
}

bool RenderGraphRuntime::QueuesPresent() const
{
	return QueuesSubmissions();
}

bool RenderGraphRuntime::QueuesSubmissions() const
{
	return impl && impl->host && impl->host->SubmissionThreadOn() && FrameAnchors::IsRenderOwner();
}

void RenderGraphRuntime::QueueOnSubmitThread(std::function<void()> a_closure)
{
	if (!impl || !impl->host) {
		a_closure();
		return;
	}
	impl->host->EnqueueOnSubmitThread(std::move(a_closure));
}

void RenderGraphRuntime::WaitBeforePresent(std::function<void()> a_wait)
{
	if (!impl || !impl->host) {
		a_wait();
		return;
	}
	impl->presentWaits.push_back(std::move(a_wait));
}

std::vector<std::function<void()>> RenderGraphRuntime::TakePresentWaits()
{
	return impl ? std::exchange(impl->presentWaits, {}) : std::vector<std::function<void()>>{};
}

void RenderGraphRuntime::MoveOwnerThread()
{
	// The host's owner-thread checks and the upload service follow the new owner.
	if (impl && impl->host) {
		impl->host->SetOwnerThread();
		if (auto* uploads = impl->host->Uploads())
			uploads->SetOwnerThread();
	}
}

void RenderGraphRuntime::ReleaseAtFrameEnd(std::shared_ptr<const void> a_owner)
{
	if (!a_owner || !impl)
		return;
	const std::lock_guard lock(impl->frameEndLock);
	impl->frameEndReleases.push_back(std::move(a_owner));
}

void RenderGraphRuntime::ReleaseAfterGpu(std::shared_ptr<const void> a_owner)
{
	if (!a_owner)
		return;
	if (!impl)
		return;
	// The queue progress below covers the graphics queue only. The arena holds a second reference until every
	// queue ORG knows reached what was submitted until now, so a reader on another queue (async compute, a graph copy) never outlives
	// the memory. The owner goes once both let go.
	if (auto* runtime = org::Runtime::Current(); runtime && runtime->Arena())
		runtime->Arena()->ReleaseAfterGpu(a_owner);
	impl->nativeReleases.push_back({ impl->host ? impl->host->SubmissionsMade() : 0, RenderGraph::Engine::Native::GraphicsProgress(), std::move(a_owner) });
	ServiceReleases();
}

void RenderGraphRuntime::ServiceReleases()
{
	if (!impl)
		return;
	const std::uint64_t retired = impl->retiredSubmissions.load(std::memory_order_acquire);
	const std::size_t before = impl->nativeReleases.size();
	std::vector<std::shared_ptr<const void>> done;
	while (!impl->nativeReleases.empty() && impl->nativeReleases.front().submissions <= retired) {
		auto& queue = impl->nativeReleases.front().queue;
		if (queue.timeline && queue.submitted && queue.timeline.GetCompletedValue() < queue.submitted)
			break;
		done.push_back(std::move(impl->nativeReleases.front().owner));
		impl->nativeReleases.pop_front();
	}
	// The owners' driver frees run on the runtime's deleter thread: they can block on the device's memory locks, which
	// streaming holds while it creates resources.
	if (!done.empty()) {
		if (auto* runtime = org::Runtime::Current())
			runtime->DestroyDetached(std::make_shared<std::vector<std::shared_ptr<const void>>>(std::move(done)), "native releases");
	}
	if (impl->nativeReleases.empty() || impl->nativeReleases.size() != before)
		impl->nativeHeadWaits = 0;
	else if (++impl->nativeHeadWaits % 2000 == 0) {
		auto& head = impl->nativeReleases.front();
		logger::warn("[ORG] native releases: the head has waited {} services; {} queued; it needs submission {} (retired {}) and queue value {} (completed {})",
			impl->nativeHeadWaits, impl->nativeReleases.size(), head.submissions, retired, head.queue.submitted,
			head.queue.timeline ? head.queue.timeline.GetCompletedValue() : 0);
	}
}
