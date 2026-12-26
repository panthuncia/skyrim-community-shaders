// RenderGraphRuntime's epoch execution: ExecuteEpoch and TryExecuteEpoch, the epoch hooks, epoch failures, the build points,
// and commands outside the epochs (EmitCommands).
// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>
#include <OpenRenderGraph/Host/EpochBuilds.h>
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <OpenRenderGraph/Host/HostStatistics.h>

#include "RenderGraphRuntimeInternal.h"

#include "Diagnostics/History/History.h"

const char* RenderGraphRuntime::Impl::SegmentLabel(Segment a_segment)
{
	// A fragment source's segment is named by its source.
	if (const char* label = RenderGraph::Frame::Revision::FragmentSegmentLabel(static_cast<std::uint32_t>(a_segment), false))
		return label;
	if (const auto* anchor = FrameAnchors::NamesOf(static_cast<std::uint32_t>(a_segment)))
		return anchor->label;
	return "CS render graph";
}

const char* RenderGraphRuntime::Impl::InputsLabel(Segment a_segment)
{
	if (const char* label = RenderGraph::Frame::Revision::FragmentSegmentLabel(static_cast<std::uint32_t>(a_segment), true))
		return label;
	if (const auto* anchor = FrameAnchors::NamesOf(static_cast<std::uint32_t>(a_segment)))
		return anchor->inputs;
	return "CS render graph: feature inputs";
}

std::uint64_t RenderGraphRuntime::TakeSubmittedSegments()
{
	return impl ? std::exchange(impl->submittedSegments, std::uint64_t{ 0 }) : 0;
}

void RenderGraphRuntime::PollEpochFailures()
{
	if (!IsActive())
		return;
	try {
		(void)impl->host->PollEpochFailures();
	} catch (const std::exception& e) {
		FaultIsFatal(fmt::format("the epochs' failures could not be read ({})", e.what()));
	}
}

bool RenderGraphRuntime::GuardedBuild(const std::function<bool()>& a_build)
{
	FrameAnchors::BeforeGpuWork("a build point");
	try {
		return a_build();
	} catch (const std::exception& e) {
		// The host's thread failed or a build threw. Nothing of the graph runs from here.
		FaultIsFatal(fmt::format("a build failed ({})", e.what()));
	}
}

bool RenderGraphRuntime::BuildIfRequested(std::string_view a_caller)
{
	if (!IsActive())
		return false;
	++buildPoints;
	return GuardedBuild([&] { return impl->builds->Poll(a_caller); });
}

bool RenderGraphRuntime::BuildsSettled() const
{
	return !impl || impl->builds->Settled();
}

bool RenderGraphRuntime::RebuildRequestedUnstaged() const
{
	return impl && impl->builds->UnstagedRebuildRequested();
}

bool RenderGraphRuntime::BuildSetupGraphs(std::string_view a_caller)
{
	if (!IsActive())
		return false;
	++buildPoints;
	return GuardedBuild([&] { return impl->builds->BuildSetupGraphs(a_caller); });
}

void RenderGraphRuntime::OnEpochFailed(std::uint32_t a_epoch, const std::string& a_error)
{
	// Epochs are segment values, so a failure outside them is the whole graph's.
	if (a_epoch >= static_cast<std::uint32_t>(Segment::Count))
		FaultIsFatal(a_error);
	FaultIsFatal(fmt::format("{} failed ({})", Impl::SegmentLabel(static_cast<Segment>(a_epoch)), a_error));
}

std::uint32_t RenderGraphRuntime::EpochOf(Segment a_segment)
{
	return static_cast<std::uint32_t>(a_segment);
}

namespace
{
	// SetEpochHooks. Work hosted in another module's epoch, for every submission path.
	std::atomic<void (*)(RenderGraphRuntime::Segment)> epochStartingHook{ nullptr };
	std::atomic<void (*)(RenderGraphRuntime::Segment)> epochCommitHook{ nullptr };
}

bool RenderGraphRuntime::ExecuteEpoch(Segment a_segment, const std::function<void(org::RenderGraph&)>& a_beforePrepare,
	std::shared_ptr<const void> a_resourceOwner)
{
	return TryExecuteEpoch(a_segment, a_beforePrepare, std::move(a_resourceOwner)) == EpochResult::Submitted;
}

void RenderGraphRuntime::SetEpochHooks(EpochHooks a_hooks)
{
	epochStartingHook.store(a_hooks.starting, std::memory_order_release);
	epochCommitHook.store(a_hooks.commit, std::memory_order_release);
}

RenderGraphRuntime::EpochResult RenderGraphRuntime::TryExecuteEpoch(Segment a_segment, const std::function<void(org::RenderGraph&)>& a_beforePrepare,
	std::shared_ptr<const void> a_resourceOwner)
{
	ZoneScopedN("CS.ORG.ExecuteEpoch");
	if (!IsActive())
		return EpochResult::Stopped;
	if (const auto starting = epochStartingHook.load(std::memory_order_acquire))
		starting(a_segment);
	// The stages that commit first and this epoch reach the submission thread together, as one group: their queue submissions can
	// share a vkQueueSubmit. A drain or a submitted point inside hands them over first.
	std::optional<org::GraphHost::SubmissionGroup> submissionGroup;
	if (QueuesSubmissions())
		submissionGroup.emplace(*impl->host);
	// An epoch submitted while another epoch's stages commit (below) counts toward that epoch's CPU time.
	const bool joined = impl->joinOpen;
	impl->joinOpen = true;
	{
		struct CloseJoin
		{
			bool& open;
			bool outer;
			~CloseJoin()
			{
				if (outer)
					open = false;
			}
		} closeJoin{ impl->joinOpen, !joined };
		// Stages whose commit point this epoch is commit first.
		FrameAnchors::BeforeGpuWork("another epoch", static_cast<std::uint32_t>(a_segment));
	}
	// Read by passes while the frame prepares and records, all before ExecuteFrame returns.
	segment = a_segment;
	ZoneText(Impl::SegmentLabel(a_segment), std::strlen(Impl::SegmentLabel(a_segment)));
	// Undeclared accesses made meanwhile on this thread (the commits, the inputs) name this epoch.
	RenderGraph::UndeclaredAccess::EpochScope undeclaredScope(Impl::SegmentLabel(a_segment));
	// The epoch's CPU side in capture tools. Its submissions carry a queue label of the same name.
	ScopedPerfEvent epochEvent(Impl::SegmentLabel(a_segment));
	const auto start = std::chrono::steady_clock::now();
	impl->TakeCompletedEpochs();
	const auto completed = std::chrono::steady_clock::now();
	try {
		// Until the first world frame an epoch with no graph builds at its submission on this thread. Afterwards every build is staged.
		if (RenderGraph::Builds::Steady() && !impl->host->Graph(EpochOf(a_segment)) && !impl->host->EpochFailed(EpochOf(a_segment)))
			FaultIsFatal(fmt::format("{} has no graph at its submission after the first world frame", Impl::SegmentLabel(a_segment)));
		std::function<void(org::RenderGraph&)> beforePrepare;
		if (a_beforePrepare) {
			beforePrepare = [&](org::RenderGraph& a_graph) {
				ScopedPerfEvent inputsEvent(Impl::InputsLabel(a_segment));
				// Work other modules keep in this epoch's graph writes its run's data first (SetEpochHooks).
				if (const auto commit = epochCommitHook.load(std::memory_order_acquire))
					commit(a_segment);
				a_beforePrepare(a_graph);
			};
		}
		impl->host->SubmitEpoch(EpochOf(a_segment), beforePrepare, a_resourceOwner);
		impl->MarkEpoch(impl->host->LastHostFrame(), a_segment);
		impl->submittedSegments |= std::uint64_t{ 1 } << static_cast<std::uint32_t>(a_segment);
		if (joined)
			return EpochResult::Submitted;
		const auto elapsed = std::chrono::steady_clock::now() - start;
		{
			// Since ExecuteEpoch's last lap (the completions): the host's call.
			const double totalUs = std::chrono::duration<double, std::micro>(elapsed).count();
			const auto& t = impl->host->LastFrameTimings();
			const double sinceCompletions = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - completed).count();
			const double hostUs = t.buildUs + t.ticketWaitUs + t.releaseUs + t.beforePrepareUs + t.checkUs + t.uploadsUs + t.submitUs + t.postUs;
			const double closeUs = (std::max)(0.0, sinceCompletions - hostUs);
			const double inputsUs = t.beforePrepareUs;
			const double submitUs = t.ticketWaitUs + t.submitUs + closeUs;
			epochTotals.inputsUs += inputsUs;
			epochTotals.submitUs += submitUs;
			epochTotals.overheadUs += (std::max)(0.0, totalUs - inputsUs - submitUs);
			++epochTotals.epochs;
		}
		return EpochResult::Submitted;
	} catch (const org::EpochCopiesBusyError& e) {
		// A revision-driven epoch ran more often since Present than it has published copies.
		// Nothing was submitted or failed, so the caller falls back for this run.
		Diagnostics::History::Note(Diagnostics::History::Kind::Skipped, Impl::SegmentLabel(a_segment), "every published copy was busy");
		if (const std::uint64_t bit = std::uint64_t{ 1 } << static_cast<std::uint32_t>(a_segment); !(impl->copiesBusyLogged & bit)) {
			impl->copiesBusyLogged |= bit;
			logger::info("[ORG] {} ran more than its {} published copies in one frame; runs past them fall back until the next Present", Impl::SegmentLabel(a_segment),
				e.copies);
		}
		return EpochResult::Skipped;
	} catch (const std::exception& e) {
		// What the host held when it failed: its runs in flight, what each waits for, and the timelines (read racily, for the report).
		logger::error("[ORG] host state at the failure: {}", impl->host->DescribeAsyncState());
		FaultIsFatal(fmt::format("{} failed ({})", Impl::SegmentLabel(a_segment), e.what()));
	}
}

bool RenderGraphRuntime::EmitCommands(void (*a_record)(void* a_user, rhi::CommandList& a_commands), void* a_user, const rhi::TimelinePoint* a_waits,
	std::uint32_t a_waitCount, const rhi::TimelinePoint* a_signals, std::uint32_t a_signalCount, const char* a_label)
{
	if (!IsActive())
		return false;
	// Stages whose commit point this is commit first.
	FrameAnchors::BeforeGpuWork("commands");
	// The commands follow the epochs still on the submission thread: queued after them, or after a drain (Native::EmitCommands).
	return RenderGraph::Engine::Native::EmitCommands(a_record, a_user, a_waits, a_waitCount, a_signals, a_signalCount, a_label);
}
