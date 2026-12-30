// The snapshot builder. One pass at a time on DCLF's preparation pool, it builds a publication's draws ahead, makes and seals the
// revision, and posts a snapshot as the frame revision's scene fragment. A Begin adopts it, without ever waiting for one.

#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/BoundaryCheck.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Revision.h"
#include "SceneRenderer/Extensions/VertexStreams.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Gpu/NamedRefs.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Observe/LeaseEvents.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/ScenePost.h"
#include "SceneRenderer/Render/Snapshot/ViewBatches.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Shading/EngineShaders.h"
#include "Snapshot/Holders.h"
#include "Utils/Zones.h"
#include <Render/Runtime/StagedUploadBatch.h>

#include <algorithm>
#include <thread>
#include <tuple>

#include <OpenRenderGraph/Host/GpuPoint.h>
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <Tracy/TracyC.h>

namespace SceneRenderer
{
	using org::async::RevisionFragment;

	void IndirectDraws::PostAheadContext()
	{
		auto post = std::make_unique<Impl::AheadPost>();
		TracyCZoneN(make, "CS.DCLF.Ahead.Make", true);
		const bool fit = impl->MakeAheadContext(post->context);
		TracyCZoneEnd(make);
		DCLF_ZONE("CS.DCLF.Ahead.Post");
		impl->PostAhead(std::move(post), fit);
	}

	bool IndirectDraws::Impl::MakeAheadContext(AheadContext& a_out)
	{
		auto& c = a_out;
		c = {};
		// The resources the next scenes are made for: a new display size's once they are handed over.
		const auto& main = AheadMain();
		if (!main || !main->scene)
			return false;
		auto* lighting = EngineShaders::Lighting();
		if (!lighting || !DrawPipelines::Get().Enabled())
			return true;
		// The main epochs' first run needs an installed publication's pipelines, and gives the masks. A load inside the session leaves the
		// new world without a publication until the first one installs, but the masks stay.
		if (!FrameIndirectStateValid() && !(epochMasks[kAsyncZPrepass].known && epochMasks[kAsyncColour].known))
			return true;
		for (const std::size_t j : { kAsyncZPrepass, kAsyncColour }) {
			const auto& masks = epochMasks[j];
			if (!masks.known)
				continue;
			DCLF_ZONE("CS.DCLF.Ahead.MainInputs");
			c.inputs[j] = PrepareMainInputs(j == kAsyncZPrepass, *main, masks.vsMask, masks.psMask);
			c.build[j] = true;
		}
		c.target = main;
		DCLF_ZONE("CS.DCLF.Ahead.Participants");
		for (auto* participant : participants)
			participant->PrepareAhead(c);
		c.valid = c.build[kAsyncZPrepass] || c.build[kAsyncColour] || c.shadow;
		return true;
	}

	void IndirectDraws::Impl::PostResourcesAhead()
	{
		// To the builder only: a second post to the coordinator in one frame would look like the next frame's input. Without both main
		// builds the draws cannot be complete.
		auto context = std::make_unique<AheadContext>();
		if (!MakeAheadContext(*context) || !context->target || !context->build[kAsyncZPrepass] || !context->build[kAsyncColour])
			return;
		resourcesAheadSlot.Post(std::move(context));
		(void)SnapshotPump();
		snapshotInputsMoved.store(true, std::memory_order_release);
		WakeSnapshotBuilder();
	}

	bool IndirectDraws::Impl::RefreshWorkContext()
	{
		resourcesAheadSlot.TakeInto(resourcesAhead);
		auto& context = snapshotBuilder.work->context;
		const auto& main = producer.inputs.main;
		if (!main || context.target == main || resourcesAhead.target != main)
			return false;
		context = resourcesAhead;
		++snapshotBuilder.contextsReplaced;
		return true;
	}

	void IndirectDraws::Impl::PostAhead(std::unique_ptr<AheadPost> a_post, bool a_fit)
	{
		// The coordinator takes the latest at the start of its pass.
		if (a_fit) {
			DCLF_ZONE("CS.DCLF.Ahead.PostFit");
			PostFit();
		}
		a_post->fit = postedFit;
		a_post->fitSerial = postedFitSerial;
		aheadSlot.Post(std::move(a_post));
		WakeScenePass(SceneWake::FrameInput);
	}

	void IndirectDraws::TakeAheadContext()
	{
		if (impl)
			impl->aheadSlot.TakeInto(impl->aheadTaken);
	}

	void IndirectDraws::Impl::PostFit()
	{
		// The buffer versions the adopted set names bound what a commit may claim.
		const auto& adopted = Adopted();
		const auto& shadow = shadowEngine->shadow;
		const auto same = [](const std::weak_ptr<const void>& a_kept, const std::shared_ptr<const void>& a_now) {
			return !a_kept.owner_before(a_now) && !a_now.owner_before(a_kept);
		};
		if (adopted.Serial() == fitSetSerial && same(fitMain, resources) && same(fitShadow, shadow))
			return;
		fitSetSerial = adopted.Serial();
		fitMain = resources;
		fitShadow = shadow;
		const auto units = [&](const Versioned& a_buffer) { return static_cast<std::uint32_t>(std::min<std::uint64_t>(NamedUnits(adopted, a_buffer), UINT32_MAX)); };
		const std::array<SceneFit, 2> fit{ SceneFitOf(adopted, *resources->scene, std::min(units(resources->visibility), units(resources->frustum))),
			shadow && shadow->scene ? SceneFitOf(adopted, *shadow->scene, units(shadow->visibility)) : SceneFit{} };
		if (fit != postedFit) {
			postedFit = fit;
			++postedFitSerial;
		}
	}

	bool IndirectDraws::FitsScene(const SceneTables& a_tables, std::uint32_t a_slot, bool a_shadow) const
	{
		if (!impl)
			return true;
		// The coordinator's copy, never the render thread's.
		const auto& posted = impl->aheadTaken;
		// The payload parts grow with the rows, so rows never wait for capacity.
		return a_slot < a_tables.objects.size() && ObjectFits(a_tables, a_slot, posted.fit[a_shadow ? 1 : 0]);
	}

	std::uint64_t IndirectDraws::SceneFitSerial() const
	{
		return impl ? impl->aheadTaken.fitSerial : 0;
	}

	void IndirectDraws::PostSnapshotWork(std::shared_ptr<const void> a_publication, std::uint64_t a_world)
	{
		if (!impl || !a_publication)
			return;
		auto& s = *impl;
		auto publication = std::static_pointer_cast<const ScenePublication>(std::move(a_publication));
		auto& store = Scene::Coordinator::Get();
		// Copy what the coordinator or frame overwrites later.
		auto work = std::make_unique<Impl::SnapshotWork>();
		work->publication = std::move(publication);
		work->context = s.aheadTaken.context;
		work->frame = store.SceneStep();
		work->world = a_world;
		// It carries what earlier passes held back.
		s.publicationDeferred.store(false, std::memory_order_seq_cst);
		// Publications made while the builder is busy coalesce here.
		s.snapshotWorkSlot.Post(std::move(work));
		(void)s.SnapshotPump();
		WakeSnapshotBuilder();
	}

	namespace
	{
		// Up to this many unread change-log entries, RunAhead's two stages run inline. The overlap would save less than the wait for a task.
		constexpr std::uint64_t kInlineStageChanges = 128;

		template <class Resources>
		void NamedAddressesOf(const NamedVersions& a_sealed, const Resources& a_resources, std::uint32_t a_frame, ResourceAddresses& a_out)
		{
			const auto& scene = *a_resources.scene;
			std::uint64_t objects = a_sealed.Of(a_resources.visibility).units;
			if constexpr (requires { a_resources.frustum; })
				objects = std::min(objects, a_sealed.Of(a_resources.frustum).units);
			Extensions::FrameBindingValuesOf(a_sealed, scene, a_frame, a_out.frameBindings, false);
			a_out.streamBuffer = Extensions::VertexStreamTaken() ? RefOf(a_sealed.Of(scene.vertexStream)) : RenderGraph::BufferRef{};
			a_out.fit = SceneFitOf(a_sealed, scene, objects);
		}

		/** @brief Whether a_work would build the snapshot posted last. The coordinator republishes shared objects only when they change. */
		bool PassesThrough(const ImplSnapshotBuilder::SnapshotBuilder::Posted& a_posted, const ImplSnapshotBuilder::SnapshotWork& a_work)
		{
			if (!a_posted.publication || !a_posted.revision || !a_work.publication)
				return false;
			// The posted revision names the addresses from before a move, and frames refuse it (AddressesCurrent).
			if (Draws::SceneBufferSet::Get().AddressesMoved())
				return false;
			const auto& next = *a_work.publication;
			const auto& prior = *a_posted.publication;
			if (next.tables != prior.tables || next.lookups != prior.lookups || next.catalog != prior.catalog || next.claims != prior.claims)
				return false;
			if (next.tablesGeneration != prior.tablesGeneration || next.togglesGeneration != prior.togglesGeneration || next.lackingCount != prior.lackingCount ||
				next.TransientWaiting() != prior.TransientWaiting() || next.built != prior.built || next.mapHidesWorld != prior.mapHidesWorld ||
				next.revision.pipelines != prior.revision.pipelines ||
				next.revision.shadowSlotKeys != prior.revision.shadowSlotKeys || next.revision.shadowKeys != prior.revision.shadowKeys)
				return false;
			const auto& c = a_work.context;
			if (c.valid != a_posted.valid || c.shadow != a_posted.shadow || c.build != a_posted.build || c.target.get() != a_posted.target ||
				c.shadowTarget.get() != a_posted.shadowTarget)
				return false;
			for (const std::size_t j : { kAsyncZPrepass, kAsyncColour })
				if (c.inputs[j].vsFrameMask != a_posted.vsMask[j] || c.inputs[j].psFrameMask != a_posted.psMask[j])
					return false;
			return true;
		}

		void ShareAheadRegion(ImplSnapshotBuilder::DrawPublication& a_out, BuildCache& a_mainCache)
		{
			KeptView<DrawInput> region;
			if (a_out.shadow)
				region = a_out.shadow->regionInputs;
			else if (a_mainCache.region.begun)
				region = a_mainCache.region.inputs.View();
			for (const std::size_t j : { kAsyncZPrepass, kAsyncColour })
				if (const auto& payload = a_out.payloads[j])
					payload->resident = region;
			if (a_out.shadow) {
				const auto* main = ImplSnapshotBuilder::NewestMainPayload(a_out);
				a_out.shadow->mainTail = main ? main->body->inputList.size() : 0;
			}
		}
	}

	void ImplSnapshotBuilder::NoteWorkTaken(std::uint64_t a_sequence)
	{
		snapshotWorkTaken.store(a_sequence, std::memory_order_seq_cst);
		if (publicationDeferred.exchange(false, std::memory_order_seq_cst))
			WakeScenePass(SceneWake::PublicationTaken);
	}

	bool ImplSnapshotBuilder::HeldBetweenWorlds() const
	{
		return !::Snapshot::Holders::Current(snapshotBuilder.held->world);
	}

	std::unique_ptr<ImplSnapshotBuilder::SnapshotWork> ImplSnapshotBuilder::WorkToBuild()
	{
		auto& b = snapshotBuilder;
		if (auto next = snapshotWorkSlot.Take())
			b.held = std::move(next);
		if (!b.held || HeldBetweenWorlds())
			return nullptr;
		bool closed = PublicationGateClosed();
		if (closed) {
			// The Begin that takes the snapshot wakes the builder only while it is flagged as waiting. Re-read the gate after setting the flag.
			publicationGated.store(true, std::memory_order_seq_cst);
			closed = PublicationGateClosed();
		}
		// A publication that moved only deltas passes through, with nothing built.
		if (!closed || (b.stage == SnapshotBuilder::Stage::Idle && !b.inputsUnposted && !snapshotInputsMoved.load(std::memory_order_acquire) && PassesThrough(b.posted, *b.held)))
			return std::move(b.held);
		++b.heldPasses;
		if (!b.heldSince && DCLF::Reports::FullStatistics())
			b.heldSince = std::chrono::steady_clock::now();
		return nullptr;
	}

	void IndirectDraws::Impl::AddressesOf(const NamedVersions& a_sealed, const MainLayout& a_layout, const Resources& a_resources, std::uint32_t a_frame, ResourceAddresses& a_out)
	{
		NamedAddressesOf(a_sealed, a_resources, a_frame, a_out);
		a_out.sequenceDecals = a_layout.sequenceDecals;
	}

	void IndirectDraws::Impl::AddressesOf(const NamedVersions& a_sealed, const ShadowResources& a_resources, std::uint32_t a_frame, ResourceAddresses& a_out)
	{
		NamedAddressesOf(a_sealed, a_resources, a_frame, a_out);
	}

	void IndirectDraws::Impl::BuildSnapshotDraws(const NamedVersions* a_sealed, const MainLayout* a_layout)
	{
		auto& b = snapshotBuilder;
		auto& work = *b.work;
		const auto start = std::chrono::steady_clock::now();
		const auto& publication = *work.publication;
		// Addresses and SRV indices come from the sealed set, never from the context: a draw that reads a version released after a growth
		// loses the device.
		AheadContext context = work.context;
		if (a_sealed && a_layout) {
			for (const std::size_t j : { kAsyncZPrepass, kAsyncColour })
				if (context.build[j] && context.target && context.target->scene)
					AddressesOf(*a_sealed, *a_layout, *context.target, context.inputs[j].frameNumber, context.inputs[j].addresses);
			if (context.shadow && context.shadowTarget && context.shadowTarget->scene)
				AddressesOf(*a_sealed, *context.shadowTarget, context.shadowInputs.frameNumber, context.shadowInputs.addresses);
		}
		b.drawsSerial = a_sealed ? a_sealed->Serial() : 0;
		std::shared_ptr<const DrawPublication> built;
		if (publication.tables && publication.lookups)
			built = RunAhead(publication.tables, context, *publication.lookups, publication.tablesGeneration, work.frame);
		b.draws = std::move(built);
		b.drawsPosted = false;
		++b.buildsStarted;
		b.payload.reset();
		b.payloadFailed = false;
		b.publicationWaited = false;
		b.timing.ahead = true;
		b.timing.aheadMs = MillisecondsSince(start);
	}

	std::shared_ptr<const IndirectDraws::Impl::DrawPublication> IndirectDraws::Impl::RunAhead(std::shared_ptr<const SceneTables> a_tables,
		const AheadContext& a_context, const Lookups& a_lookups, std::uint32_t a_generation, std::uint32_t a_frame)
	{
		DCLF_ZONE("CS.DCLF.BuildAhead");
		auto out = std::make_shared<DrawPublication>();
		out->tables = a_tables;
		// Journals keep changes back to the oldest position any backing holds.
		const auto oldest = [](PayloadPart a_part) { return PayloadPools::OldestContentEpoch(a_part).value_or(~std::uint64_t{ 0 }); };
		const TablesContentEpochs oldestTables{ oldest(PayloadPart::Objects), oldest(PayloadPart::Extras), oldest(PayloadPart::Geometries) };
		const auto& c = a_context;
		const bool buildMain = c.valid && c.target && c.target->scene;
		// The main and shadow builds share the region, and its journal begins once per publication.
		if (buildMain)
			mainCache.region.begun = false;
		std::array<MainInputs, 2> inputs;
		std::array<const MainInputs*, 2> segmentIn{};
		std::array<MainPayload*, 2> segmentOut{};
		for (const std::size_t j : { kAsyncZPrepass, kAsyncColour }) {
			if (!buildMain || !c.build[j])
				continue;
			MainInputs& in = inputs[j];
			in = c.inputs[j];
			in.frameNumber = a_frame;
			in.tablesGeneration = a_generation;
			in.materialRowsOldestContentEpoch = oldest(PayloadPart::MaterialRows);
			in.pipelineRowsOldestContentEpoch = oldest(PayloadPart::PipelineRows);
			in.inputsOldestContentEpoch = oldest(PayloadPart::Inputs);
			out->payloads[j] = AcquirePayload();
			segmentIn[j] = &in;
			segmentOut[j] = out->payloads[j].get();
		}
		// Stage 0 makes the stream views and the participants' shared halves. The main build reads the stream views only in Finish, so the
		// two stages can overlap.
		auto& pairStats = mainRows.pairStats;
		const auto stagesStart = std::chrono::steady_clock::now();
		Draws::MainBuildStages mainBuild(segmentIn, *a_tables, a_lookups, segmentOut, mainRows, mainCache);
		const AheadBuild build{ *out, c, *a_tables, a_lookups, a_generation, a_frame, mainCache.region,
			pairStats };
		const auto stage = [&](std::size_t a_stage) {
			const auto start = std::chrono::steady_clock::now();
			if (a_stage == 0) {
				out->streams = MakeStreamViews(objectStore, extrasStore, geometryStore, oldestTables, a_tables, *a_tables, a_generation, a_frame);
				pairStats.streamsMs += MillisecondsSince(start);
				// Every shared half must be followed by BuildPayload.
				if (buildMain)
					for (auto* participant : participants)
						participant->BuildPayloadShared(build);
			} else {
				mainBuild.Run();
				pairStats.mainMs += MillisecondsSince(start);
			}
		};
		const auto unread = [a_generation](const LogCursor& a_cursor, const auto& a_log) -> std::uint64_t {
			return a_cursor.Continues(a_log, a_generation) ? a_cursor.Unread(a_log).size() : kInlineStageChanges + 1;
		};
		const bool smallChange = unread(objectStore.cursor, a_tables->changeLog) + unread(geometryStore.cursor, a_tables->geometryLog) <= kInlineStageChanges;
		if (buildMain && !smallChange) {
			::RenderGraph::Frame::SharedExecutor().ParallelFor("CS.DCLF.BuildAhead.Stages", 2, 1, [&](std::size_t a_begin, std::size_t a_end) {
				DCLF_ZONE("CS.DCLF.BuildAhead.StagesShards");
				for (std::size_t s = a_begin; s < a_end; ++s)
					stage(s);
			});
			++pairStats.overlapped;
			++snapshotBuilder.stagesPooled;
		} else {
			stage(0);
			if (buildMain)
				stage(1);
			snapshotBuilder.stagesInline += buildMain && smallChange ? 1u : 0u;
		}
		++pairStats.aheads;
		if (!buildMain) {
			pairStats.stagesMs += MillisecondsSince(stagesStart);
			return out;
		}
		mainBuild.Finish(out->streams);
		pairStats.stagesMs += MillisecondsSince(stagesStart);
		for (auto* participant : participants)
			participant->BuildPayload(build);
		ShareAheadRegion(*out, mainCache);
		return out;
	}

	namespace
	{
		std::atomic<org::async::SerializedTaskPump*> builderPump{ nullptr };
	}

	void Draws::WakeSnapshotBuilder()
	{
		if (auto* pump = builderPump.load(std::memory_order_acquire))
			(void)pump->Notify();
	}

	org::async::SerializedTaskPump& IndirectDraws::Impl::SnapshotPump()
	{
		// Never destroyed, since a revision's completion may still wake it during process teardown.
		static auto* pump = [this] {
			auto* created = &::RenderGraph::Frame::MakeLane(
				{ "DCLF snapshot builder", ::RenderGraph::Frame::Executor::Preparation, org::async::TaskDispatch::Cpu },
				[this] { SnapshotPass(); });
			builderPump.store(created, std::memory_order_release);
			return created;
		}();
		return *pump;
	}

	/** @brief True once nothing is left to wait for. The view batches must be GPU ready before the snapshot is posted. */
	bool IndirectDraws::Impl::ViewBatchesReady()
	{
		auto& b = snapshotBuilder;
		if (!b.payload || !b.draws) {
			if (b.viewBatches)
				b.viewBatches->Reset();
			return true;
		}
		if (!b.viewBatches)
			b.viewBatches = std::make_shared<Draws::ViewBatchBuilder>();
		const auto& publication = *b.work->publication;
		Draws::ViewBatchInputs in;
		// The lists' background compaction reads the publication's lookups and catalog after newer ones replaced it.
		in.keep = std::make_shared<std::tuple<HeldPublication<"view batches' build">, HeldDraws<"view batches' build (draws)">, std::shared_ptr<const ScenePayload>>>(
			b.work->publication, b.draws, b.payload);
		in.tables = b.draws->tables.get();
		in.lookups = publication.lookups.get();
		in.catalog = publication.catalog.get();
		in.payload = b.payload.get();
		in.main = NewestMainPayload(*b.draws);
		in.shadow = b.draws->shadow.get();
		in.uploads = producer.inputs.uploads.lock();
		in.forwardOnly = !producer.inputs.cpuPipeline;
		return b.viewBatches->Ready(in);
	}

	bool IndirectDraws::Impl::PayloadSettled()
	{
		const auto& b = snapshotBuilder;
		return (b.payload || b.payloadFailed || !PayloadWanted()) && ViewBatchesReady();
	}

	void IndirectDraws::Impl::SnapshotPass()
	{
		DCLF_ZONE("CS.DCLF.SnapshotBuilder");
		// Never on the render thread.
		retiredSnapshots.Drop();
		// The world ended: let go of what was kept for its last scene, unless a make waits for its recordings (then a later pass does).
		// Work of a new world stays, since its publication may be the only one that names what changed.
		if (const std::uint64_t asked = builderLeavesAsked.load(std::memory_order_acquire);
			asked != builderLeavesApplied && snapshotBuilder.stage != SnapshotBuilder::Stage::Recordings) {
			builderLeavesApplied = asked;
			auto& b = snapshotBuilder;
			const auto ended = [](const std::unique_ptr<SnapshotWork>& a_work) { return a_work && !::Snapshot::Holders::Current(a_work->world); };
			if (auto next = snapshotWorkSlot.Take())
				b.held = std::move(next);
			if (ended(b.held)) {
				b.held.reset();
				b.heldSince.reset();
			}
			if (ended(b.work))
				b.work.reset();
			b.draws.reset();
			b.payload.reset();
			b.payloadSource.reset();
			b.payloadFailed = false;
			if (b.viewBatches)
				b.viewBatches->Reset();
			b.posted = {};
			b.sealedInputs = {};
			b.inputsUnposted = false;
			b.stage = b.work ? SnapshotBuilder::Stage::Make : SnapshotBuilder::Stage::Idle;
			shadowEngine->aheadShadow = {};
			mainRows.products.clear();
			mainRows.productDirty.MarkEvery();
			sourceKeepsLeft = true;
		}
		// The payload chains keep their last versions' sources, and those the world's draws. They let go once no build is in flight, unless
		// a new world's work came first.
		if (sourceKeepsLeft && (snapshotBuilder.work || snapshotBuilder.held))
			sourceKeepsLeft = false;
		else if (sourceKeepsLeft && PayloadPools::ReleaseKeeps())
			sourceKeepsLeft = false;
		ResetIdlePayloads();
		if (producerReportWanted.exchange(false, std::memory_order_acq_rel))
			producerReportSlot.Post(std::make_unique<std::string>(ProducerReport()));
		auto& b = snapshotBuilder;
		auto& rv = revisions;
		using Stage = SnapshotBuilder::Stage;
		const auto takeWork = [&](std::unique_ptr<SnapshotWork> a_next) {
			const std::uint64_t sequence = a_next->publication ? a_next->publication->sequence : 0;
			if (b.lastPublication && sequence > b.lastPublication + 1)
				snapshotsCoalesced.fetch_add(sequence - b.lastPublication - 1, std::memory_order_relaxed);
			b.lastPublication = sequence;
			NoteWorkTaken(sequence);
			b.work = std::move(a_next);
			if (const auto since = std::exchange(b.heldSince, std::nullopt))
				b.heldMs.push_back(MillisecondsSince(*since));
			b.stamp = b.work->world;
			b.buildsDiscarded += b.draws && !b.drawsPosted ? 1u : 0u;
			b.draws.reset();
			b.timing = {};
			b.stage = Stage::Make;
			b.fresh = true;
			publicationGated.store(false, std::memory_order_relaxed);
		};
		const auto waitsFor = [&](const char* a_what) { builderWaitsFor.store(a_what, std::memory_order_relaxed); };
		const auto waitsForWork = [&](const char* a_none) {
			waitsFor(!b.held ? a_none : HeldBetweenWorlds() ? "the next world's first publication" :
															  "its publication gate, to take a held publication");
		};
		++b.passes;
		try {
			for (;;) {
				if (b.stage == Stage::Recordings) {
					// The recordings' completion wakes the builder.
					const auto collected = rv.assembler.Collect();
					const bool failedHere = std::any_of(collected.failures.begin(), collected.failures.end(),
						[&](const auto& a_failure) { return a_failure.sequence == b.sealedSequence; });
					// Only once the frame will adopt it. A failed payload posts the snapshot without one.
					if (!b.payload && PayloadWanted())
						PublishPayload();
					(void)rv.assembler.TrySelect();
					auto lease = rv.assembler.AcquireActive();
					if (lease && lease->Sequence() >= b.sealedSequence && PayloadSettled()) {
						b.timing.recordingsMs = MillisecondsSince(b.sealedAt);
						PostSnapshot(std::move(lease));
						b.inputsUnposted = false;
						b.stage = Stage::Idle;
					} else if (failedHere) {
						// A recording failed or was dropped by a graph build.
						revisionReuse.valid = false;
						b.stage = Stage::Make;
					} else {
						waitsFor(!lease || lease->Sequence() < b.sealedSequence   ? "the sealed revision's recordings" :
								 b.payload || b.payloadFailed || !PayloadWanted() ? "the view batches' upload" :
								 PublicationGateClosed()                          ? "its publication gate, to publish a payload" :
																					"the payload's upload");
						return;
					}
					continue;
				}
				// One build per adoption: new work is taken while the publication gate is open, or by a make for moved inputs.
				if (auto next = WorkToBuild())
					takeWork(std::move(next));
				if (!b.work || !b.work->publication) {
					waitsForWork("a publication");
					++b.idlePasses;
					return;
				}
				// Only deltas moved, so the last snapshot serves this publication too. Not while the inputs name a build state whose builds are
				// pending: the frame would run that state's conditions with recordings of the old builds. Nor while a make that took newer inputs has
				// not posted, since the posted snapshot is of the older ones.
				const bool inputsBuilt = !producer.inputs.build || producer.inputs.build->serial <= Draws::BuiltBuildSerial();
				if (b.stage == Stage::Make && std::exchange(b.fresh, false) && !b.inputsUnposted && !snapshotInputsMoved.load(std::memory_order_acquire) && inputsBuilt &&
					PassesThrough(b.posted, *b.work)) {
					b.draws = b.posted.draws;
					b.payload = b.posted.payload;
					b.payloadFailed = false;
					b.drawsSerial = b.posted.drawsSerial;
					b.publicationWaited = false;
					++b.passedThrough;
					PostSnapshot(b.posted.revision);
					b.stage = Stage::Idle;
					continue;
				}
				if (b.stage == Stage::Idle) {
					// The move listener only wakes the builder.
					if (!snapshotInputsMoved.exchange(false, std::memory_order_acq_rel) && !Draws::SceneBufferSet::Get().AddressesMoved()) {
						waitsForWork("a publication or new inputs");
						++b.idlePasses;
						return;
					}
					b.timing = {};
					// This make's snapshot closes the gate again, so with inputs that move every frame a held publication would never find it open.
					if (b.held && !HeldBetweenWorlds()) {
						takeWork(std::move(b.held));
						b.fresh = false;
					}
				}
				snapshotInputsMoved.store(false, std::memory_order_release);
				b.inputsUnposted = true;
				const auto start = std::chrono::steady_clock::now();
				const std::uint64_t before = rv.assembler.LatestSequence();
				const std::uint64_t growths = rv.growthWaits, builds = rv.buildWaits, staleBuilds = rv.staleBuildWaits;
				const auto& publication = *b.work->publication;
				MakeRevision(publication, publication.commitFrame);
				b.timing.shapesMs += MillisecondsSince(start);
				if (rv.assembler.LatestSequence() != before || revisionReuse.reusedNow) {
					b.sealedSequence = rv.assembler.LatestSequence();
					b.sealedAt = std::chrono::steady_clock::now();
					const auto& sealed = producer.inputs;
					b.sealedInputs = { sealed.mainGeneration, sealed.epochBuilds, sealed.build };
					// A snapshot must never pair draws and a revision of different versions.
					const auto& versions = rv.revisionVersions;
					const bool contextReplaced = RefreshWorkContext();
					if (!b.draws || contextReplaced || b.drawsSerial != versions->Serial())
						BuildSnapshotDraws(versions.get(), rv.revisionLayout.get());
					b.payloadFailed = false;
					PublishPayload();
					b.stage = Stage::Recordings;
					continue;
				}
				// Without main resources, post the publication alone so the frame still gets its tables. Otherwise a pending growth or build wakes the
				// builder.
				if (!producer.inputs.main) {
					if (!b.draws)
						BuildSnapshotDraws(nullptr, nullptr);
					PostSnapshot(nullptr);
					b.inputsUnposted = false;
					b.stage = Stage::Idle;
					waitsFor("main resources");
					return;
				}
				b.stage = Stage::Waiting;
				waitsFor(rv.growthWaits != growths         ? "a buffer growth" :
						 rv.buildWaits != builds           ? "a graph build it asked for" :
						 rv.staleBuildWaits != staleBuilds ? "inputs that name the staged builds" :
															 "the builds of a newer build state");
				return;
			}
		} catch (const std::exception& e) {
			::RenderGraph::Fatal("DCLF snapshot builder", fmt::format("its pass threw: {}", e.what()));
		}
	}

	bool IndirectDraws::Impl::PayloadWanted() const
	{
		const auto& b = snapshotBuilder;
		return b.draws && b.draws->streams && (NewestMainPayload(*b.draws) || b.draws->shadow);
	}

	void IndirectDraws::Impl::PublishPayload()
	{
		auto& b = snapshotBuilder;
		if (b.payload || b.payloadFailed || !PayloadWanted())
			return;
		// Each part has one source in flight at a time.
		if (!PayloadPools::Settle())
			return;
		if (auto source = std::move(b.payloadSource); source && source->keep == b.draws) {
			b.payload = PayloadPools::Finish(*source);
			b.payloadFailed = !b.payload;
			return;
		}
		// Publish only a payload the frame will adopt: after a Begin took the last snapshot.
		if (PublicationGateClosed()) {
			// That Begin wakes the builder only while flagged. Re-read the gate after setting the flag.
			publicationGated.store(true, std::memory_order_seq_cst);
			if (PublicationGateClosed()) {
				b.publicationsWaited += std::exchange(b.publicationWaited, true) ? 0u : 1u;
				return;
			}
		}
		publicationGated.store(false, std::memory_order_relaxed);
		auto source = PayloadPools::MakeSource(b.draws, *b.draws->streams, NewestMainPayload(*b.draws), b.draws->shadow.get());
		if (!source || !PayloadPools::Post(source, producer.inputs.uploads.lock())) {
			b.payloadFailed = true;
			return;
		}
		if (PayloadPools::Settle()) {
			b.payload = PayloadPools::Finish(*source);
			b.payloadFailed = !b.payload;
			return;
		}
		b.payloadSource = std::move(source);
	}

	void IndirectDraws::Impl::PostSnapshot(org::async::RevisionAssembler::Lease a_revision)
	{
		auto& b = snapshotBuilder;
		const auto& inputs = producer.inputs;
		auto snapshot = std::make_shared<SceneSnapshot>();
		snapshot->serial = ++b.serial;
		snapshot->publication = b.work->publication;
		snapshot->draws = b.draws;
		if (b.draws && b.draws->streams)
			DCLF::Diagnostics::Notify(DCLF::Diagnostics::GeometryPosted{ *b.draws->streams });
		b.drawsPosted = true;
		snapshot->payload = b.payload;
		snapshot->revision = std::move(a_revision);
		snapshot->emptyRecordings = revisions.emptyRecordings;
		// With a revision, what it was sealed from, since its recordings are of those builds.
		const SnapshotBuilder::SealedInputs of = snapshot->revision ? b.sealedInputs :
		                                                              SnapshotBuilder::SealedInputs{ inputs.mainGeneration, inputs.epochBuilds, inputs.build };
		// Without both main payloads for the current main resources, frames make no claims.
		bool complete = b.draws != nullptr && inputs.main != nullptr;
		for (const std::size_t j : { kAsyncZPrepass, kAsyncColour })
			complete = complete && b.draws->payloads[j] && b.draws->payloads[j]->inputs.addresses.identity == inputs.main.get();
		snapshot->drawsComplete = complete && snapshot->revision != nullptr;
		if (!snapshot->drawsComplete) {
			snapshotsWithoutDraws.fetch_add(1, std::memory_order_relaxed);
			// Builder lane.
			static std::uint64_t s_loggedWorld = ~std::uint64_t{ 0 };
			if (std::exchange(s_loggedWorld, b.stamp) != b.stamp) {
				const auto payloadState = [&](std::size_t a_index) -> std::string {
					if (!b.draws)
						return "no draws";
					const auto& payload = b.draws->payloads[a_index];
					if (!payload)
						return "none";
					return payload->inputs.addresses.identity == inputs.main.get() ? "built" : "built for other main resources";
				};
				logger::warn(
					"[DCLF] snapshot {} has no complete draws: draws {}, main resources {}, revision {}, Z-prepass payload {}, colour payload {}; world {}, "
					"publication {}, its build context: valid {}, Z-prepass {}, colour {}, shadow {}",
					snapshot->serial, b.draws != nullptr, inputs.main != nullptr, snapshot->revision != nullptr, payloadState(kAsyncZPrepass), payloadState(kAsyncColour), b.stamp,
					snapshot->publication ? snapshot->publication->sequence : 0, b.work->context.valid, b.work->context.build[kAsyncZPrepass],
					b.work->context.build[kAsyncColour], b.work->context.shadow);
			}
		}
		snapshot->epochBuilds = of.epochBuilds;
		snapshot->build = of.build;
		snapshot->mainGeneration = of.mainGeneration;
		// The versions fragment its recordings were made for. The frame drops a revision of another one and a new one is made.
		if (snapshot->revision) {
			const auto& fragment = snapshot->revision->Fragment(SceneRevisions::kVersionsSlot);
			snapshot->frameVersions = fragment && fragment == revisions.versionsFragment ? revisions.frameVersions : kUnknownFrameVersions;
		}
		// The CPU pipeline draws every list, so a forward-only set serves the GPU-driven graph alone.
		if (b.payload) {
			if (const auto& set = b.viewBatches ? b.viewBatches->Set() : nullptr; set && b.viewBatches->For() == b.payload.get()) {
				if (!set->serial)
					set->serial = snapshot->serial;
				snapshot->viewBatches = set;
			} else if (b.posted.payload == b.payload && b.posted.viewBatches && b.posted.viewBatches->forwardOnly == !inputs.cpuPipeline) {
				snapshot->viewBatches = b.posted.viewBatches;
			}
		}
		// For PassesThrough.
		auto& posted = b.posted;
		if (snapshot->revision && snapshot->drawsComplete && snapshot->payload) {
			const auto& context = b.work->context;
			posted.publication = b.work->publication;
			posted.draws = b.draws;
			posted.payload = b.payload;
			posted.viewBatches = snapshot->viewBatches;
			posted.revision = snapshot->revision;
			posted.drawsSerial = b.drawsSerial;
			posted.valid = context.valid;
			posted.shadow = context.shadow;
			posted.build = context.build;
			posted.target = context.target.get();
			posted.shadowTarget = context.shadowTarget.get();
			for (const std::size_t j : { kAsyncZPrepass, kAsyncColour }) {
				posted.vsMask[j] = context.inputs[j].vsFrameMask;
				posted.psMask[j] = context.inputs[j].psFrameMask;
			}
		} else {
			posted = {};
		}
		// A replaced one is dropped here on the builder.
		RenderGraph::Frame::Revision::Fragment posting;
		posting.serial = snapshot->serial;
		if (snapshot->revision) {
			posting.frameVersions = snapshot->frameVersions;
			for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(RenderGraphRuntime::Segment::Count); ++segment)
				if (const auto kind = static_cast<RenderGraphRuntime::Segment>(segment); SceneRenderer::IsDclfSegment(kind))
					posting.builds.emplace_back(RenderGraphRuntime::EpochOf(kind), snapshot->epochBuilds[segment]);
		}
		// The post takes back a scene of a world that ended meanwhile, so it doesn't live on through the menu.
		snapshot->world = snapshotBuilder.stamp;
		posting.value = std::move(snapshot);
		snapshotPosted.store(posting.serial, std::memory_order_relaxed);
		ScenePost::Post(std::move(posting));
		snapshotsBuilt.fetch_add(1, std::memory_order_relaxed);
		// Only the statistics report empties the records.
		if (DCLF::Reports::FullStatistics())
			snapshotTimings.Push(b.timing);
	}

	std::shared_ptr<const void> IndirectDraws::AdoptedPublication() const
	{
		return impl && impl->adoptedSnapshot ? impl->adoptedSnapshot->publication : nullptr;
	}

	void IndirectDraws::AdoptedFrameValues(std::span<FrameValueTarget> a_out) const
	{
		if (!impl || !impl->scene || !impl->adoptedSet)
			return;
		const auto& adopted = *impl->adoptedSet;
		const auto& scene = *impl->scene;
		// FrameValues' buffer order: the built-in row sets, then the registered ones.
		for (std::size_t b = 0; b < a_out.size(); ++b) {
			const std::size_t pool = b - scene.frameValues.size();
			const Versioned* buffer = b < scene.frameValues.size() ? &scene.frameValues[b] : (pool < scene.framePools.size() ? &scene.framePools[pool] : nullptr);
			if (!buffer || !*buffer || !adopted.UnitsOf(*buffer))
				continue;
			const auto& entry = adopted.Of(*buffer);
			a_out[b] = { RefOf(entry), entry.srvIndex, entry.units, entry.serial, entry.deviceAddress, entry.bytes };
		}
	}

	std::shared_ptr<const void> IndirectDraws::PublicationOf(const std::shared_ptr<const void>& a_scene)
	{
		const auto* snapshot = static_cast<const Impl::SceneSnapshot*>(a_scene.get());
		return snapshot ? snapshot->publication : nullptr;
	}

	std::uint64_t IndirectDraws::SerialOf(const std::shared_ptr<const void>& a_scene)
	{
		const auto* snapshot = static_cast<const Impl::SceneSnapshot*>(a_scene.get());
		return snapshot ? snapshot->serial : 0;
	}

	std::uint64_t IndirectDraws::WorldOf(const std::shared_ptr<const void>& a_scene)
	{
		const auto* snapshot = static_cast<const Impl::SceneSnapshot*>(a_scene.get());
		return snapshot ? snapshot->world : 0;
	}

	namespace
	{
		/** @brief A render's take and the world end's pass-over run on different threads. A late lower serial would close the gate for good. */
		void RaiseTo(std::atomic<std::uint64_t>& a_value, std::uint64_t a_to)
		{
			for (std::uint64_t seen = a_value.load(std::memory_order_acquire);
				a_to > seen && !a_value.compare_exchange_weak(seen, a_to, std::memory_order_seq_cst);) {
			}
		}
	}

	void IndirectDraws::SceneTaken(const std::shared_ptr<const void>& a_scene)
	{
		if (!impl)
			return;
		auto& s = *impl;
		s.sceneTakenThisBegin = true;
		const auto* snapshot = static_cast<const Impl::SceneSnapshot*>(a_scene.get());
		// A failed feature's posts have no serial.
		if (!snapshot || !snapshot->serial)
			return;
		// The builder may make the next one. Its own wake, since an adoption may come later or not at all (a held or dropped fragment).
		RaiseTo(s.snapshotTaken, snapshot->serial);
		if (s.publicationGated.load(std::memory_order_seq_cst))
			WakeSnapshotBuilder();
	}

	void IndirectDraws::ScenePassedOver(const std::shared_ptr<const void>& a_scene)
	{
		const auto* snapshot = static_cast<const Impl::SceneSnapshot*>(a_scene.get());
		if (!impl || !snapshot || !snapshot->serial)
			return;
		RaiseTo(impl->snapshotTaken, snapshot->serial);
		WakeSnapshotBuilder();
	}

	void IndirectDraws::InstallScene(const std::shared_ptr<const void>& a_scene)
	{
		if (!impl || !a_scene)
			return;
		auto& s = *impl;
		DCLF_ZONE("CS.DCLF.Snapshot.Install");
		auto snapshot = std::static_pointer_cast<const Impl::SceneSnapshot>(a_scene);
		const std::uint32_t frame = Scene::FrameView::Get().NextSceneStep();
		// Its staged builds attached just before.
		if (snapshot->revision && s.adoptedSnapshot && s.adoptedSnapshot->revision && snapshot->epochBuilds != s.adoptedSnapshot->epochBuilds)
			++s.stagedAdoptions;
		s.restageWatch.NoteInput();
		if (snapshot->build && snapshot->build->serial > Draws::AttachedBuildSerial())
			Draws::PublishAttachedBuildState(snapshot->build);
		// Made for a new display size's main resources, which the frame runs from now on.
		if (s.pendingResources && snapshot->draws && snapshot->draws->payloads[kAsyncColour] &&
			snapshot->draws->payloads[kAsyncColour]->inputs.addresses.identity == s.pendingResources.get())
			s.AdoptPendingMain();
		TracyCZoneN(adoptVersions, "CS.DCLF.Snapshot.AdoptVersions", true);
		const auto versions = snapshot->revision ? snapshot->revision->Get<NamedVersions>(Impl::SceneRevisions::kVersionsSlot) : nullptr;
		if (versions && versions->AdoptAll()) {
			if (s.growthAdoptedFrame == ~0u)
				s.growthAdoptedFrame = frame;
		}
		TracyCZoneEnd(adoptVersions);
		s.revisions.active = snapshot->revision;
		s.adoptedSet = versions.get();
		s.installedDraws = snapshot->draws;
		if (s.installedPayload != snapshot->payload) {
			DCLF_ZONE("CS.DCLF.Snapshot.InstallPayload");
			// The replaced versions stay until submitted work retires, since a frame without EndFrame may have read them.
			PayloadPools::BindInstalled(::RenderGraph::Frame::Retirement::SubmittedPoint());
			s.installedPayload = snapshot->payload;  // the snapshot holds it too, so the builder does the final release
			if (s.installedPayload)
				s.payloadsInstalled.fetch_add(1, std::memory_order_relaxed);
			PayloadPools::Install(s.installedPayload);
			Extensions::InstallPayloadProducts(s.installedPayload ? &s.installedPayload->products : nullptr);
		}
		s.snapshotStale = false;
		++s.snapshotsAdopted;
		if (const auto& publication = snapshot->publication; publication && DCLF::Reports::FullStatistics())
			s.adoptionLatency.push_back(frame >= publication->commitFrame ? frame - publication->commitFrame : 0u);
		// Released on the builder.
		{
			DCLF_ZONE("CS.DCLF.Snapshot.RetireReplaced");
			if (auto replaced = std::exchange(s.adoptedSnapshot, std::move(snapshot)))
				s.retiredSnapshots.Push(replaced.Take());
		}
		WakeSnapshotBuilder();
	}

	void IndirectDraws::LeaveWorld()
	{
		if (!impl)
			return;
		auto& s = *impl;
		// As at an adoption.
		PayloadPools::BindInstalled(::RenderGraph::Frame::Retirement::SubmittedPoint());
		PayloadPools::Install(nullptr);
		Extensions::InstallPayloadProducts(nullptr);
		s.installedPayload.reset();
		s.installedDraws.reset();
		s.revisions.active = {};
		s.adoptedSet = nullptr;
		s.snapshotStale = true;
		if (auto replaced = std::exchange(s.adoptedSnapshot, nullptr))
			s.retiredSnapshots.Push(replaced.Take());
		s.builderLeavesAsked.fetch_add(1, std::memory_order_acq_rel);
		WakeSnapshotBuilder();
	}

	void IndirectDraws::DropScene(const std::shared_ptr<const void>& a_scene, RenderGraph::Frame::Revision::FragmentDrop a_why, std::string_view a_text,
		std::span<const std::uint32_t> a_epochs)
	{
		if (!impl || !a_scene)
			return;
		using Drop = RenderGraph::Frame::Revision::FragmentDrop;
		auto& s = *impl;
		auto snapshot = std::static_pointer_cast<const Impl::SceneSnapshot>(a_scene);
		// Fatal: DCLF's builds are made for the host's configuration, so a refusal is a schedule bug, not a reason to build again.
		if (a_why == Drop::Refused) {
			std::string epochs;
			for (const auto epoch : a_epochs)
				epochs += fmt::format("{}{}", epochs.empty() ? "" : ", ", epoch);
			::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("scene {}'s staged builds of epochs [{}] were refused at its adoption: {}", snapshot->serial, epochs, a_text));
		}
		const auto kind = static_cast<std::size_t>(a_why);
		++s.scenesDropped[kind];
		s.snapshotStale = true;
		static constexpr std::array<const char*, 4> kWhy{ "recorded against other frame versions", "recorded on a replaced build", "its staged builds were refused",
			"superseded" };
		if (++s.scenesDroppedLogged <= 16 || s.scenesDroppedLogged % 100 == 0)
			logger::info("[DCLF] scene {} not adopted ({}): {} ({} not adopted)", snapshot->serial, kWhy[kind], a_text, s.scenesDroppedLogged);
		// A replacing build still to come (a_epochs) is a new input, as is a new build state. Without one, scenes dropped for their builds this
		// often are a schedule bug.
		if (a_why == Drop::BuildReplaced && !a_epochs.empty()) {
			s.restageWatch.NoteInput();
		} else if (a_why == Drop::BuildReplaced) {
			const std::uint64_t stateSerial = s.buildState ? s.buildState->serial : 0;
			if (stateSerial != s.restageInputSerial) {
				s.restageInputSerial = stateSerial;
				s.restageWatch.NoteInput();
			}
			s.restageWatch.NoteMiss(fmt::format("scene {} was dropped for its builds with build state {}: {}", snapshot->serial, stateSerial, a_text));
		}
		s.retiredSnapshots.Push(std::move(snapshot));
		s.snapshotInputsMoved.store(true, std::memory_order_release);
		WakeSnapshotBuilder();
	}

	std::uint64_t IndirectDraws::SceneRecordedFrames() const
	{
		return impl ? impl->sceneRecordedFrames.load(std::memory_order_acquire) : 0;
	}

	void IndirectDraws::Impl::CheckSceneVersions(const SceneSnapshot& a_snapshot)
	{
		// Each epoch's recordings must bind the versions the frame now reads, of DCLF's buffers and the frame's textures.
		auto* host = RenderGraphRuntime::Get().Host();
		if (!host || !a_snapshot.revision) {
			sceneVersionsStale = false;
			return;
		}
		const std::uint64_t revision = ::RenderGraph::Frame::Revision::Mark().revision;
		if (versionsCheckedScene == a_snapshot.serial && versionsCheckedRevision == revision)
			return;
		versionsCheckedScene = a_snapshot.serial;
		versionsCheckedRevision = revision;
		using R = SceneRevisions;
		std::string stale;
		for (std::uint32_t e = 0, epochs = EpochCount(); e < epochs && stale.empty(); ++e) {
			const auto recordings = a_snapshot.revision->Get<RevisionRecordings>(R::kRecordingSlot + e);
			if (!recordings || recordings->recordings.empty() || !recordings->recordings.front())
				continue;
			const auto& recording = *recordings->recordings.front();
			if (recording.copies.empty() || host->EpochRecordingVersionsCurrent(recording, 0))
				continue;
			stale = fmt::format("the {} epoch's recording binds a version the frame does not read: {}", EpochTraitsOf(e).name, host->EpochRecordingStaleVersion(recording, 0));
		}
		sceneVersionsStale = !stale.empty();
		if (!sceneVersionsStale)
			return;
		++staleSceneVersions;
		// While DCLF draws, a revision that changes what its scene binds waits for that scene, so a stale one is a schedule bug. While it
		// does not draw, the scene covers nothing.
		if (!Scene::FrameView::Get().NotDrawingYet())
			::RenderGraph::Frame::Driver::NoteTapError(::RenderGraph::Frame::Driver::TapError::StaleRecording, ::RenderGraph::Frame::SegmentId::Count,
				fmt::format("DCLF: scene {} at frame revision {}: {}", a_snapshot.serial, revision, stale));
		else if (staleSceneVersions <= 8 || staleSceneVersions % 100 == 0)
			logger::info("[DCLF] scene {} at frame revision {} covers nothing until DCLF's next scene: {} ({} in all)", a_snapshot.serial, revision, stale,
				staleSceneVersions);
	}

	bool IndirectDraws::Impl::AdoptedCurrent() const
	{
		const auto& adopted = adoptedSnapshot;
		if (!adopted || !adopted->revision || !adopted->drawsComplete || !installedPayload)
			return false;
		// The main resources change only before DCLF first draws.
		for (const std::size_t j : { kAsyncZPrepass, kAsyncColour })
			if (!adopted->draws || !adopted->draws->payloads[j] || adopted->draws->payloads[j]->inputs.addresses.identity != resources.get())
				return false;
		// The scene's staged builds attached with it.
		if (auto* host = RenderGraphRuntime::Get().Host())
			for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(RenderGraphRuntime::Segment::Count); ++segment) {
				const auto kind = static_cast<RenderGraphRuntime::Segment>(segment);
				if (SceneRenderer::IsDclfSegment(kind) && adopted->epochBuilds[segment] != host->BuildGeneration(RenderGraphRuntime::EpochOf(kind)))
					return false;
			}
		return true;
	}

	void IndirectDraws::AfterSceneStep()
	{
		if (!impl)
			return;
		auto& s = *impl;
		s.UpdateConditionsAtAdoption();
		s.CountSceneKept();
		// After every adoption of this Begin, so a revision that left the scene stopped DCLF first.
		if (s.adoptedSnapshot)
			s.CheckSceneVersions(*s.adoptedSnapshot);
	}

	void IndirectDraws::Impl::UpdateConditionsAtAdoption()
	{
		// The conditions follow the variables this revision adopted, so their builds are asked for here and never in the frame.
		if (auto* host = RenderGraphRuntime::Get().Host(); host && RenderGraphRuntime::Get().IsActive()) {
			RegisterGraphBuilds();
			FollowDisplaySize();
			Draws::UpdateGraphConditions();
		}
	}

	void IndirectDraws::Impl::CountSceneKept()
	{
		if (!std::exchange(sceneTakenThisBegin, false))
			++snapshotFramesKept;
	}

	void IndirectDraws::NoteScenePassDone(std::uint32_t a_frame)
	{
		if (impl)
			impl->scenePassDoneFrame.store(a_frame, std::memory_order_release);
	}

	std::uint32_t IndirectDraws::ScenePassDoneFrame() const
	{
		return impl ? impl->scenePassDoneFrame.load(std::memory_order_acquire) : 0;
	}

	bool IndirectDraws::SnapshotWorkTaken(std::uint64_t a_publication)
	{
		if (!impl || impl->snapshotWorkTaken.load(std::memory_order_seq_cst) >= a_publication)
			return true;
		// Read again after the flag: the builder may have taken it in between.
		impl->publicationDeferred.store(true, std::memory_order_seq_cst);
		return impl->snapshotWorkTaken.load(std::memory_order_seq_cst) >= a_publication;
	}

	std::string IndirectDraws::DescribeBuilderWait() const
	{
		if (!impl)
			return "none";
		const auto& s = *impl;
		return fmt::format("{} (scene {} posted, {} taken, scene pass done for frame {}, publication {} taken)", s.builderWaitsFor.load(std::memory_order_relaxed),
			s.snapshotPosted.load(std::memory_order_relaxed), s.snapshotTaken.load(std::memory_order_acquire),
			s.scenePassDoneFrame.load(std::memory_order_acquire), s.snapshotWorkTaken.load(std::memory_order_acquire));
	}

	void IndirectDraws::BindAdopted()
	{
		// After the frame's last submission, so the point covers its own GPU work. Bind even when stale.
		if (!impl)
			return;
		const std::uint64_t point = ::RenderGraph::Frame::Retirement::SubmittedPoint();
		if (impl->adoptedSet)
			impl->adoptedSet->Bind(point);
		PayloadPools::BindInstalled(point);
		impl->framePayloadMade = false;
	}

	bool IndirectDraws::MakeFramePayload()
	{
		if (!impl)
			return false;
		impl->framePayloadMade = PayloadPools::MakeFramePayload(impl->framePayload);
		return impl->framePayloadMade;
	}

	void IndirectDraws::NoteEventAdoption(double a_ms, std::uint32_t a_frames)
	{
		if (!impl || !DCLF::Reports::FullStatistics())
			return;
		impl->eventAdoptionMs.push_back(a_ms);
		impl->eventAdoptionFrames.push_back(a_frames);
	}

	bool IndirectDraws::RegisterHolders()
	{
		::Snapshot::Holders::Register({ .name = "DCLF.SceneSnapshots", .bound = ::Snapshot::Holders::Bound::World, .side = ::Snapshot::Holders::Side::Any, .count = [] { return ::Snapshot::Holders::Count{ .items = ::Snapshot::Holders::Live<Impl::SceneSnapshot>::Alive() }; }, .holds = "a built scene snapshot: its publication, draws and view batches", .end = [] { Get().LeaveWorldWrites(); }, .order = ::Snapshot::Holders::EndOrder::IndirectDrawsWrites });
		::Snapshot::Holders::Register({ .name = "DCLF.IndirectDraws.Adopted", .bound = ::Snapshot::Holders::Bound::World, .side = ::Snapshot::Holders::Side::Render, .count = [] {
				const auto* s = Get().impl.get();
				if (!s)
					return ::Snapshot::Holders::Count{};
				return ::Snapshot::Holders::Count{ .items = (s->adoptedSnapshot ? 1u : 0u) + (s->installedPayload ? 1u : 0u) + (s->installedDraws ? 1u : 0u) }; }, .holds = "the render side's adopted scene snapshot, installed payload and draws", .end = [] {
					Get().LeaveWorld();
					Get().LeaveWorldVisibility(); }, .endSide = ::Snapshot::Holders::Side::Render, .order = ::Snapshot::Holders::EndOrder::IndirectDraws });
		::Snapshot::Holders::Register({ .name = "DCLF.Visibility.Armed", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Render, .count = [] {
										   const auto* s = Get().impl.get();
										   ::Snapshot::Holders::Count count;
										   if (!s || !s->scene || !s->scene->visibilityReadback)
											   return count;
										   s->scene->visibilityReadback->armed.ForEach([&](const Draws::VisibilityReadback::Armed& a_armed) {
											   count.oldest = count.items++ ? std::min<std::uint64_t>(count.oldest, a_armed.frame) : a_armed.frame;
										   });
										   return count; }, .watch = true, .holds = "a visibility region's frame, until its GPU work is done: its scene tables and their retirement (oldest: its scene frame)" });
		::Snapshot::Holders::Register({ .name = "DCLF.CommitStagedPool", .bound = ::Snapshot::Holders::Bound::Process, .side = ::Snapshot::Holders::Side::Render, .count = [] {
										   const auto* s = Get().impl.get();
										   if (!s)
											   return ::Snapshot::Holders::Count{};
										   ::Snapshot::Holders::Count count{ .items = s->commitStagedPool.size() };
										   for (const auto& batch : s->commitStagedPool)
											   count.bytes += batch ? batch->PageBytes() : 0;
										   return count;
									   },
			.limit = "the batches in flight, and at most three free after the next commit's acquire (AcquireStagedBatch); free pages are trimmed once idle",
			.varies = "the batches in flight now",
			.holds = "a staged upload batch for the commits, and its kept mapped pages" });
		return true;
	}

	namespace
	{
		[[maybe_unused]] const bool g_indirectDrawsHolders = IndirectDraws::RegisterHolders();
	}
}
