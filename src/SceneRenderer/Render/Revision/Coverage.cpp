// The render thread's side of the scene revisions: the build point, the revision inputs, and which epochs the adopted snapshot covers.

#include "SceneRenderer/Extensions/FrameRowSets.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Epochs/BuildState.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Epochs/ScheduleExecutor.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Passes/DeferredRanges.h"
#include "SceneRenderer/Shading/FrameGlobals.h"

#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/RecipeTable.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Frame/VariablesLane.h"
#include "Snapshot/FrameCamera.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <Render/Runtime/IDescriptorService.h>
#include <Render/Runtime/IUploadService.h>

namespace SceneRenderer
{
	void IndirectDraws::BuildPoint()
	{
		auto* host = RenderGraphRuntime::Get().Host();
		if (!host)
			return;
		auto& rv = impl->revisions;
		// DCLF's builds are only staged here. A Begin attaches one with the snapshot recorded on it, so a frame keeps its graph.
		rv.explicitBuilds = true;
		impl->RegisterGraphBuilds();
		// Only the first build point makes the graph conditions here. Later they change at a Begin, with the revision that carried their
		// variables.
		Draws::FirstGraphConditions();
		impl->BuildIfAsked();
		// A failed build stops the graph.
		if (!RenderGraphRuntime::Get().IsActive())
			return;
		impl->SettleBuildState();
		impl->ReleaseTicketsForRecordings(*host, RenderGraphRuntime::Get().TakeSubmittedSegments());
	}

	void IndirectDraws::Impl::BuildIfAsked()
	{
		ServeRevisionRequests();
		// Through the runtime, so a lost device stops the graph instead of throwing into the frame.
		if (revisions.explicitBuilds && RenderGraphRuntime::Get().BuildIfRequested("Drawcall Limit Fix's build point"))
			++revisions.builds;
		PostRevisionInputs();
	}

	void IndirectDraws::Impl::ReleaseTicketsForRecordings(org::GraphHost& a_host, std::uint64_t a_submitted)
	{
		// A recording waits for the slot of its epoch's unsubmitted ticket, so epochs the last frame skipped give theirs back. Hosted epochs
		// have none of their own.
		if (!revisions.explicitBuilds || !recordingsOutstanding.load(std::memory_order_acquire))
			return;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e)
			if (const auto segment = EpochTraitsOf(e).segment;
				EpochTraitsOf(e).hostedBy == kNoEpoch && !(a_submitted & (std::uint64_t{ 1 } << static_cast<std::uint32_t>(segment))))
				revisions.ticketsReleased += a_host.ReleaseEpochTicket(RenderGraphRuntime::EpochOf(segment)) ? 1 : 0;
	}

	void IndirectDraws::NoteRevisionInputs()
	{
		if (impl)
			impl->PostRevisionInputs();
	}

	namespace
	{
		/** @brief kMAIN's shape in the revision a_versions names, all of it addressed. Zero before the first adoption. */
		void NativeMainSize(const RenderGraph::Frame::Revision::FragmentVersions& a_versions, bool a_depth, MainViewport& a_out)
		{
			namespace Vars = RenderGraph::Frame::Vars;
			a_out.width = a_out.height = 0;
			if (!a_versions.variables)
				return;
			const auto shapes = Vars::Lane::ValueIn(*a_versions.variables, Vars::EngineTargetShapes());
			const auto& target = a_depth ? shapes.depths[static_cast<std::size_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN)] :
			                               shapes.colours[static_cast<std::size_t>(RE::RENDER_TARGETS::kMAIN)];
			a_out.width = target.width;
			a_out.height = target.height;
		}
	}

	void IndirectDraws::Impl::PostRevisionInputs()
	{
		// Inputs can be posted before the first build point.
		RegisterGraphBuilds();
		RevisionInputs next;
		next.main = AheadMain();
		for (auto* participant : participants)
			participant->PostInputs(next);
		next.scene = scene;
		if (auto* host = RenderGraphRuntime::Get().Host()) {
			// Each segment records on its staged build when there is one. A staging in any segment makes every recording again.
			for (std::size_t segment = 0; segment < next.epochBuilds.size(); ++segment) {
				const auto kind = static_cast<RenderGraphRuntime::Segment>(segment);
				const auto epoch = RenderGraphRuntime::EpochOf(kind);
				const std::uint64_t staged = host->StagedGeneration(epoch);
				next.epochBuilds[segment] = staged ? staged : host->BuildGeneration(epoch);
				if (SceneRenderer::IsDclfSegment(kind))
					next.dclfBuilds[segment] = next.epochBuilds[segment];
			}
			if (auto* descriptors = host->Descriptors()) {
				next.resourceHeap = descriptors->GetSRVDescriptorHeap().GetHandle();
				next.samplerHeap = descriptors->GetSamplerDescriptorHeap().GetHandle();
			}
			next.asyncEpochs = host->AsyncEpochs();
			next.timestampMode = host->CurrentRecordingTimestampMode();
			next.uploads = host->RetainUploads();
		}
		next.build = CurrentBuildState();
		// Of the build the recordings are of, not the attached ones: the frame runs these conditions once it adopts the scene.
		{
			const auto& conditions = next.build->Conditions();
			next.cpuPipeline = conditions.cpuPipeline;
		}
		next.shadowCandidates = ShadowViews::Rendered().Candidates();
		next.mainKnown = mainEpochInputs.known;
		next.viewport = mainEpochInputs.viewport;
		next.blockSizes = mainEpochInputs.blockSizes;
		// A frame revision's pending versions while its closure has DCLF epochs.
		auto frameVersions = RenderGraph::Frame::Revision::NextFragmentVersions();
		// kMAIN's shape in that revision, since the engine's live viewport takes a new window size before the frame's targets do.
		for (const std::size_t shape : { kDepthShape, kColourShape })
			if (next.mainKnown[shape])
				NativeMainSize(frameVersions, shape == kDepthShape, next.viewport[shape]);
		// Views without a target use the main colour viewport.
		for (const auto& slot : ViewSlots()) {
			const auto& view = View(slot.view);
			const bool target = Extensions::ViewEntryOf(slot.view).area == Api::ViewArea::Target;
			next.views[ViewIndex(slot.view)] = { view.resources, view.targets,
				target ? (view.resources ? view.resources->width : 0u) : next.viewport[kColourShape].width,
				target ? (view.resources ? view.resources->height : 0u) : next.viewport[kColourShape].height, DepthRangeOf(slot.view),
				view.techniquesLeftOut.load(std::memory_order_relaxed) };
		}
		Extensions::PostSceneResourceInputs(next.resourceInputs);
		Extensions::PostFrameRowSetRows(next.poolRows);
		next.frameVersions = std::move(frameVersions.versions);
		next.frameVersionsSerial = frameVersions.serial;
		const auto& previous = postedInputs;
		next.mainGeneration = previous.mainGeneration + (next.main != previous.main ? 1u : 0u);
		const bool same = !DifferingField(next, previous);
		// What the producer reads by itself, such as the index pool's fragmentation. Nothing else would wake the builder in a still scene.
		const std::uint64_t volatiles = VolatileInputs(next);
		const bool volatilesMoved = std::exchange(postedVolatiles, volatiles) != volatiles;
		if (same && previous.generation) {
			if (volatilesMoved) {
				snapshotInputsMoved.store(true, std::memory_order_release);
				WakeSnapshotBuilder();
			}
			return;
		}
		next.generation = previous.generation + 1;
		postedInputs = next;
		revisionInputsSlot.Post(std::make_unique<RevisionInputs>(std::move(next)));
		(void)SnapshotPump();
		snapshotInputsMoved.store(true, std::memory_order_release);
		WakeSnapshotBuilder();
	}

	bool IndirectDraws::DecideCoverage()
	{
		// Before anything covers or draws. The view batches are null in GPU mode.
		Direct::FrameStart(impl->InstalledViewBatches());
		auto& rv = impl->revisions;
		auto* host = RenderGraphRuntime::Get().Host();
		impl->DecideEpochCoverage(host);
		// All claims epochs or none, except dormant ones, which draw nothing in this install.
		bool main = true;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs && main; ++e)
			main = !EpochTraitsOf(e).claims || EpochTraitsOf(e).dormant || rv.covered[e];
		// A deferred range that a CS stage's pass draws has no epoch, so that pass must be in the frame's graphs.
		main = main && Draws::GpuRangeHostsReady();
		rv.uncoveredFrames += main ? 0 : 1;
		const std::uint32_t frame = Scene::FrameView::Get().SceneStep();
		if (!main && rv.firstUncovered.empty())
			rv.firstUncovered = fmt::format("frame {}: {}", frame, CoverageState());
		// While DCLF draws, an epoch must be covered or named the engine's. The frame driver checks the claims epochs, and tells a lost device
		// or a stopped graph apart.
		if (main && !Scene::FrameView::Get().NotDrawingYet())
			for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e)
				if (const auto& traits = EpochTraitsOf(e);
					!rv.covered[e] && rv.notDrawn[e] == NotDrawnReason::None && RenderGraph::Frame::Recipes::Table::CoveredSegment(traits.segment))
					RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::Uncovered, RenderGraph::Frame::SegmentId::Count,
						fmt::format("DCLF: the {} epoch of frame {} is not covered: {}", traits.name, frame, CoverageState()));
		for (const auto& slot : ViewSlots())
			impl->DecideViewCoverage(slot.view, host, main, frame);
		return main;
	}

	std::string IndirectDraws::CoverageState() const
	{
		const auto& s = *impl;
		const auto& adopted = s.adoptedSnapshot;
		const auto* payload = s.InstalledScenePayload();
		auto* host = RenderGraphRuntime::Get().Host();
		using R = Impl::SceneRevisions;
		const auto& active = s.revisions.active;
		const auto& versionsFragment = active ? active->Fragment(R::kVersionsSlot) : nullptr;
		const auto versions = versionsFragment ? versionsFragment->Value<NamedVersions>() : nullptr;
		std::string epochs;
		for (std::uint32_t e = 0, count = EpochCount(); e < count; ++e) {
			// What DecideEpochCoverage read for it: its shape and its owner's recording.
			std::string inputs;
			if (!s.revisions.covered[e] && active) {
				const auto owner = EpochTraitsOf(e).hostedBy != kNoEpoch ? EpochTraitsOf(e).hostedBy : e;
				const auto recordings = active->Get<RevisionRecordings>(R::kRecordingSlot + owner);
				const bool recorded = recordings && !recordings->recordings.empty() && recordings->recordings.front();
				const char* recording = !recorded ? "none" : host && host->EpochRecordingCurrent(*recordings->recordings.front()) ? "current" :
				                                                                                                                    "stale";
				// The builder's reason when it sealed this revision, or else its last one's.
				std::string why;
				if (const auto* empty = adopted ? adopted->emptyRecordings.get() : nullptr; !recorded && empty && !empty->why[owner].empty())
					why = empty->sequence == active->Sequence() ?
					          fmt::format(", none at its seal: {}", empty->why[owner]) :
					          fmt::format(", none at the builder's last seal (revision {}, this one {}): {}", empty->sequence, active->Sequence(), empty->why[owner]);
				inputs = fmt::format(" [shape {}, recording {}{}]", active->Fragment(R::kShapeSlot + e) != nullptr, recording, why);
			}
			epochs += fmt::format("{}{} {}{}{}", e ? ", " : "", EpochTraitsOf(e).name,
				s.revisions.covered[e]                          ? std::string("covered") :
				s.revisions.notDrawn[e] != NotDrawnReason::None ? fmt::format("not drawn ({})", NotDrawnReasonName(s.revisions.notDrawn[e])) :
																  std::string("UNCOVERED"),
				EpochTraitsOf(e).claims ? " (claims)" : "", inputs);
		}
		std::string builds;
		for (std::size_t segment = 0; segment < static_cast<std::size_t>(RenderGraphRuntime::Segment::Count); ++segment)
			if (const auto kind = static_cast<RenderGraphRuntime::Segment>(segment); SceneRenderer::IsDclfSegment(kind))
				builds += fmt::format("{}{} {}/{}", builds.empty() ? "" : ", ", RenderGraphRuntime::SegmentName(kind), adopted ? adopted->epochBuilds[segment] : 0,
					host ? host->BuildGeneration(RenderGraphRuntime::EpochOf(kind)) : 0);
		const char* revisionSet = !versions ? "none" : versions.get() == s.adoptedSet ? "the same" :
		                                                                                "ANOTHER";
		return fmt::format(
			"adopted snapshot serial {} (revision {}, draws complete {}, current {}, versions stale {}, addresses current {}, frame versions {}, builds "
			"{} (recorded on/attached), main generation {} against {}), newest taken dropped {}, payload {}, adopted set {}, revision's set {}, "
			"pools {}, CPU pipeline {} (view batches {}, forward batches {}); epochs: {}",
			adopted ? adopted->serial : 0, adopted && adopted->revision, adopted && adopted->drawsComplete, s.AdoptedCurrent(), s.sceneVersionsStale,
			!s.adoptedSet || SceneBufferSet::Get().AddressesCurrent(*s.adoptedSet),
			adopted ? adopted->frameVersions : 0,
			builds,
			adopted ? adopted->mainGeneration : 0, s.postedInputs.mainGeneration, s.snapshotStale, !payload ? "none" : FrameValues::Get().Available() ? "installed" :
																																						"installed, NO FRAME VALUES",
			s.adoptedSet ? "named" : "none", revisionSet, PayloadPools::Available(),
			Draws::AttachedGraphConditions().cpuPipeline, Direct::FrameBatches() != nullptr, Direct::ForwardBatches() != nullptr, epochs);
	}

	void IndirectDraws::Impl::DecideEpochCoverage(org::GraphHost* a_host)
	{
		using R = SceneRevisions;
		auto& rv = revisions;
		auto* host = a_host;
		// Covered only when the adopted snapshot is current and its recording matches the graph as built now. There is no fallback.
		rv.covered.fill(false);
		const auto& active = rv.active;
		const auto& versionsFragment = active ? active->Fragment(R::kVersionsSlot) : nullptr;
		const auto versions = versionsFragment ? versionsFragment->Value<NamedVersions>() : nullptr;
		const auto* payload = InstalledScenePayload();
		// Only a current scene covers, and one that binds a version the frame does not read covers nothing (CheckSceneVersions).
		bool snapshot = adoptedSnapshot && adoptedSnapshot->drawsComplete && AdoptedCurrent() && !sceneVersionsStale && payload && PayloadPools::Available() &&
		                FrameValues::Get().Available();
		// A scene sealed before an idle buffer move may name old addresses. The move wakes the producer to seal a new one.
		if (snapshot && adoptedSet && !SceneBufferSet::Get().AddressesCurrent(*adoptedSet))
			snapshot = false;
		const bool current = host && snapshot && versions && versions.get() == adoptedSet;
		// Frames between a growth's adoption and the first draws that use its versions.
		if (current && snapshot && growthAdoptedFrame != ~0u) {
			const std::uint32_t frameNow = Scene::FrameView::Get().SceneStep();
			if (DCLF::Reports::FullStatistics())
				growthToDraws.push_back(frameNow >= growthAdoptedFrame ? frameNow - growthAdoptedFrame : 0u);
			growthAdoptedFrame = ~0u;
		}
		// On the CPU pipeline an epoch needs its shape, the view batches, a live site and, with CPU pipeline passes, a current recording.
		if (current && snapshot && Draws::AttachedGraphConditions().cpuPipeline) {
			const bool batches = Direct::FrameBatches() != nullptr;
			for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e) {
				const auto& traits = EpochTraitsOf(e);
				const bool live = traits.shape != ShapeKind::View || Direct::ViewSiteLive(traits.index);
				bool recorded = true;
				if (const auto owner = traits.hostedBy != kNoEpoch ? traits.hostedBy : e; Draws::CpuPipelineRecords(owner)) {
					const auto recordings = active->Get<RevisionRecordings>(R::kRecordingSlot + owner);
					recorded = recordings && !recordings->recordings.empty() && recordings->recordings.front() && host &&
					           host->EpochRecordingCurrent(*recordings->recordings.front()) && (traits.hostedBy == kNoEpoch || recordings->Carries(e));
				}
				rv.covered[e] = batches && live && recorded && active->Fragment(R::kShapeSlot + e) != nullptr && (traits.hostedBy == kNoEpoch || rv.covered[traits.hostedBy]);
			}
		} else if (current && snapshot)
			for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e) {
				// Its host's recordings must include a hosted epoch's passes.
				const auto hostedBy = EpochTraitsOf(e).hostedBy;
				const auto recordings = active->Get<RevisionRecordings>(R::kRecordingSlot + (hostedBy != kNoEpoch ? hostedBy : e));
				rv.covered[e] = recordings && !recordings->recordings.empty() && recordings->recordings.front() &&
				                (hostedBy == kNoEpoch ? host->EpochRecordingCurrent(*recordings->recordings.front()) : rv.covered[hostedBy] && recordings->Carries(e));
				// Without forward batches nothing draws the forward objects. The adopted scene always has them in the GPU-driven graph.
				if (EpochTraitsOf(e).segment == RenderGraphRuntime::Segment::Forward && !Direct::ForwardBatches())
					rv.covered[e] = false;
				// The same for first person's colour.
				if (const auto& traits = EpochTraitsOf(e); traits.shape == ShapeKind::View && traits.index < Api::kMaxViewSets &&
														   Extensions::ViewInCpuPipeline(Api::ViewSetAt(traits.index)) && Extensions::ViewEntryOf(Api::ViewSetAt(traits.index)).shape.forwardPart &&
														   !Direct::ForwardBatches())
					rv.covered[e] = false;
			}
		// From what this frame's Begin adopted only. An uncovered epoch without a reason is a defect.
		const bool notDrawing = Scene::FrameView::Get().NotDrawingYet();
		const bool loading = FrameGlobals::Current().loading;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e) {
			const auto& traits = EpochTraitsOf(e);
			if (traits.dormant)
				rv.covered[e] = false;
			const bool shape = active && active->Fragment(R::kShapeSlot + e) != nullptr;
			const bool hostNotDrawn = traits.hostedBy != kNoEpoch && rv.notDrawn[traits.hostedBy] != NotDrawnReason::None;
			rv.notDrawn[e] = rv.covered[e]  ? NotDrawnReason::None :
			                 traits.dormant ? NotDrawnReason::Dormant :
			                 notDrawing     ? NotDrawnReason::NotDrawing :
			                 loading        ? NotDrawnReason::LoadScreen :
			                 !shape         ? NotDrawnReason::NoShape :
			                 hostNotDrawn   ? NotDrawnReason::HostNotDrawn :
			                                  NotDrawnReason::None;
		}
		bool ran = false;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e) {
			rv.uncovered[e] += rv.covered[e] || EpochTraitsOf(e).dormant ? 0 : 1;
			ran = ran || rv.covered[e];
		}
		// A frame revision with DCLF epochs waits for DCLF's scene only while they run.
		if (ran)
			sceneRecordedFrames.fetch_add(1, std::memory_order_release);
	}

	std::shared_ptr<const FamilyPipelines> IndirectDraws::AdoptedFamilyPipelines(Api::DrawFamily a_family) const
	{
		if (!impl)
			return nullptr;
		const auto& active = impl->revisions.active;
		if (!active)
			return nullptr;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs; ++e) {
			const auto& traits = EpochTraitsOf(e);
			if (traits.shape != ShapeKind::Main || traits.index != kDepthShape)
				continue;
			const auto& fragment = active->Fragment(Impl::SceneRevisions::kShapeSlot + e);
			const auto frame = fragment ? fragment->Value<PassFrame>() : nullptr;
			return frame ? frame->families[static_cast<std::size_t>(a_family)] : nullptr;
		}
		return nullptr;
	}

	void IndirectDraws::Impl::DecideViewCoverage(ViewKind a_kind, org::GraphHost* a_host, bool a_main, std::uint32_t a_frame)
	{
		// The view's feature decides from these, so all are filled.
		const auto& rv = revisions;
		const auto& epochs = ViewEpochsOf(a_kind).epochs;
		auto& view = View(a_kind);
		const auto& r = view.resources;
		Api::ViewCoverage coverage;
		coverage.main = a_main;
		coverage.on = Extensions::ViewRegistered(a_kind);
		coverage.epochsCovered = rv.covered[epochs[0]] && (epochs[1] == kNoEpoch || rv.covered[epochs[1]]);
		coverage.targetImported = r && r->target;
		coverage.rebuildPending = r && r->rebuildPending;
		coverage.mainResourcesCurrent = r && r->main && r->main == resources && r->main->native[1];
		coverage.rebuildRequested = a_host && RenderGraphRuntime::Get().RebuildRequestedUnstaged();
		coverage.frame = a_frame;
		// A set without its own rule draws whenever its epochs and target are there.
		const auto& entry = Extensions::ViewEntryOf(a_kind);
		const bool covered = entry.covered ? entry.covered(coverage) : coverage.on && coverage.epochsCovered && coverage.targetImported;
		SetViewCovered(a_kind, covered);
	}

	bool IndirectDraws::Impl::EpochCovered(std::uint32_t a_epoch) const
	{
		return a_epoch < revisions.covered.size() && revisions.covered[a_epoch];
	}
}
