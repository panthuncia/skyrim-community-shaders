#include "Scene.h"

#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneObservers.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Observe/SoleHolds.h"
#include "SceneRenderer/Observe/Spread.h"
#include "SceneRenderer/Runtime/SceneScheduler.h"
#include "SceneRenderer/Scene/Coordinator/Internal.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

#include <ranges>

namespace DCLF::Diagnostics
{
	namespace
	{
		/** @brief A replayed publication wrote the marked rows alone instead of copying whole. */
		std::string FamiliesKept(const std::array<std::uint64_t, Extensions::kTableFamilySlots>& a_kept)
		{
			std::string line;
			const auto families = Extensions::RegisteredTableFamilies();
			for (std::size_t f = 0; f < families.size(); ++f)
				line += fmt::format("{}{} kept {} ({} replayed)", f ? ", " : "", families[f].name, a_kept[f], Extensions::TakeTableFamilyReplays(static_cast<std::uint32_t>(f)));
			return line;
		}

		std::string ReasonsText(const std::array<std::uint64_t, SceneRenderer::kSetWaitReasons>& a_counts)
		{
			std::string text;
			for (std::size_t why = 0; why < a_counts.size(); ++why)
				if (a_counts[why])
					text += fmt::format("{}{} {}", text.empty() ? "" : ", ", SceneRenderer::kSetWaits[why].name, a_counts[why]);
			return text.empty() ? "nothing" : text;
		}

		std::string ParallelForLine()
		{
			static std::unordered_map<std::string, ::RenderGraph::Frame::Executor::ParallelForStatistics> last;
			// A flush ends a window early, so the renders since the last report divide the time.
			static std::uint64_t lastRender = 0;
			const auto render = Scene::FrameView::Get().RenderSerial();
			const double frames = static_cast<double>(std::max<std::uint64_t>(render - std::exchange(lastRender, render), 1));
			std::string line;
			for (const auto& now : ::RenderGraph::Frame::SharedExecutor().GetParallelForStatistics(true)) {
				auto& before = last[now.name];
				if (now.calls != before.calls)
					line += fmt::format("{}{}: {} calls, {} chunks ({} by helpers), {} blocked {:.3f} ms/frame (peak {:.0f} us)", line.empty() ? "" : "; ", now.name,
						now.calls - before.calls, now.chunks - before.chunks, now.helperChunks - before.helperChunks, now.blocked - before.blocked,
						double(now.blockedNanoseconds - before.blockedNanoseconds) / 1e6 / frames, double(now.maxBlockedNanoseconds) / 1e3);
				before = now;
			}
			return line.empty() ? line : "[DCLF] parallel-for waits (callers waiting after their last chunk): " + line;
		}
	}

	std::string SceneView::FanoutLine(Scene::Coordinator& s)
	{
		auto& f = s.fanoutStats;
		if (!f.rounds && !f.joinRounds && !f.subtreeRounds)
			return {};
		auto line = fmt::format(
			"[DCLF] scene fan-out ({} pool workers): walk rounds {} ({} on the pool), entries {} ({} on the pool, {} chunks), "
			"light-path entries written in full at the merge {}; join rounds {} ({} on the pool), joins {}",
			::RenderGraph::Frame::SharedExecutor().Workers(), f.rounds, f.parallelRounds, f.entries, f.parallelEntries, f.chunks, f.lightMissed, f.joinRounds,
			f.joinParallelRounds, f.joinEntries);
		line += fmt::format("; subtree rounds {} ({} on the pool), roots {} ({} on the pool), geometries {}, prepare {:.2f} ms, merge {:.2f} ms", f.subtreeRounds,
			f.subtreeParallelRounds, f.subtreeRoots, f.subtreeParallelRoots, f.subtreeGeometries, f.subtreePrepareMs, f.subtreeMergeMs);
		f = {};
		return line;
	}

	std::string SceneView::PlacementLine(Scene::Coordinator& s)
	{
		auto& p = s.placementStats;
		std::string line, writers;
		const auto add = [&line](const std::string& a_part) { line += (line.empty() ? "[DCLF] placement plan: " : "; ") + a_part; };
		for (std::size_t i = 0; i < Scene::moveWriterCalls.size(); ++i)
			if (const auto calls = Scene::moveWriterCalls[i].exchange(0, std::memory_order_relaxed))
				writers += fmt::format("{}{} {}", writers.empty() ? "" : ", ", Scene::moveWriterNames[i], calls);
		if (p.roots)
			add(fmt::format("roots: {} listed ({} of still roots on a move event)", p.roots, p.stillRoots));
		if (!writers.empty())
			add("move writers' calls: " + writers);
		if (p.fadeRootsUnmirrored)
			add(fmt::format("{} fade roots listed with no mirror record yet (their seeds hold the node's values)", p.fadeRootsUnmirrored));
		p = {};
		return line;
	}

	std::string SceneView::MirrorLines(SceneMirror& m)
	{
		std::string text = fmt::format(
			"[DCLF] scene mirror: {} nodes, {} geometries, {} properties, {} alphas; {} captures applied, {} detaches, {} updates ({} to objects it holds "
			"no record of)\n",
			m.nodes.size(), m.geometries.size(), m.properties.size(), m.alphas.size(), std::exchange(m.applied, 0), std::exchange(m.detached, 0), std::exchange(m.updates, 0),
			std::exchange(m.updatesUnheld, 0));
		if (m.lightEvictions)
			text += fmt::format("[DCLF] scene mirror evictions: {} lights and cameras named by an attach out of the world (detached by no hook)\n", std::exchange(m.lightEvictions, 0));
		if (m.evictions)
			text += fmt::format("[DCLF] scene mirror evictions: {} records named by an attach out of the world ({} records with them: left the world by no detach a hook saw) <- MIRROR EVICTED; first: {}\n",
				std::exchange(m.evictions, 0), std::exchange(m.evictedRecords, 0), std::exchange(m.firstEviction, {}));
		text += fmt::format(
			"[DCLF] scene mirror order: {} updates replayed after a capture numbered before them, {} skipped as older than their record's capture, {} "
			"records a capture left to a newer one\n",
			std::exchange(m.replayed, 0), std::exchange(m.stale, 0), std::exchange(m.superseded, 0));
		text += fmt::format("[DCLF] scene mirror, {}\n", MirrorFieldCounts("updated fields:", std::exchange(m.updated, {})));
		text += TakeMirrorParityLines();
		return text;
	}

	std::string SceneView::MirrorReadLines(Scene::Coordinator& s)
	{
		auto& m = s.mirrorReads;
		std::string text;
		for (std::size_t r = 0; r < m.reads.size(); ++r) {
			if (!m.reads[r])
				continue;
			text += fmt::format("{}{} {} reads ({} with a record missing)", text.empty() ? "" : "; ", Scene::Coordinator::kMirrorReadNames[r], m.reads[r], m.unmirrored[r]);
		}
		m = {};
		if (text.empty())
			return {};
		return fmt::format("[DCLF] mirror reads: {}\n", text);
	}

	std::string SceneView::SceneLines(Scene::Coordinator& s)
	{
		using Tables = SceneTables;
		const auto& tables = s.tables;
		auto& delta = s.delta;
		auto& reportedChangeCounts = s.reportedChangeCounts;
		std::string text;
		if (const double n = delta.walks) {
			std::uint64_t total = 0;
			std::string causes;
			for (std::uint32_t i = 0; i < kChangeCauseCount; ++i) {
				const auto notes = tables.changeCounts[i] - reportedChangeCounts[i];
				total += notes;
				if (notes)
					causes += fmt::format("{}{} {:.1f}", causes.empty() ? "" : ", ", kChangeCauseNames[i], notes / n);
			}
			reportedChangeCounts = tables.changeCounts;
			text += fmt::format("[DCLF] change log: {:.1f} changes a frame, by column: {} ({} entries held)\n", static_cast<double>(total) / n,
				causes.empty() ? "-" : causes, tables.changeLog.Size());
		}
		if (auto& r = s.materialRecordStats; r.passes) {
			const double n = static_cast<double>(r.passes);
			text += fmt::format(
				"[DCLF] material records (the scene work's, from captures and the frame's sources): {:.1f} captures applied, {:.2f} records "
				"rewritten, {} rewrites waiting on a later frame's sources, {} uncovered; {:.1f} signature samples, {:.2f} applications to "
				"{:.1f} slots; {:.1f} watched transforms a pass{}\n",
				r.captured / n, r.rewritten / n, r.retried, r.uncovered, r.samples / n, r.applications / n, r.slotsApplied / n, r.transformsWatched / n,
				r.uncovered ? " <- MATERIAL PORT" : "");
			r = {};
		}
		s.ComponentsReportText(Api::ReportPoint::SceneCoordinatorMaterials, text);
		if (auto& ms = s.materialSnapshotStats; ms.captured || ms.made || ms.missing) {
			text += fmt::format(
				"[DCLF] material captures (the scene work's records): {} captured ({} replacing an older one, {} older than the held one), {} "
				"let go unused, {} held; {} records made by the scene work, {} uncovered, {} joined with none{}\n",
				ms.captured, ms.replaced, ms.stale, ms.aged, s.materialSnapshots.size(), ms.made, ms.uncovered, ms.missing, ms.uncovered ? " <- MATERIAL PORT" : "");
			if (ms.fieldsMoved) {
				// The most-moved words, without the reference count at +0x8.
				std::vector<std::pair<std::uint32_t, std::uint32_t>> words;
				for (std::uint32_t w = 0; w < ms.wordMoved.size(); ++w)
					if (ms.wordMoved[w] && w != 2)
						words.emplace_back(ms.wordMoved[w], w * 4);
				std::sort(words.begin(), words.end(), std::greater<>());
				std::string classes;
				for (const auto& [vtable, count] : ms.fieldsMovedBy)
					if (vtable)
						classes += fmt::format("{}image+{:#x}: {}", classes.empty() ? "" : ", ", reinterpret_cast<std::uintptr_t>(vtable) - REL::Module::get().base(), count);
				std::string list;
				for (std::size_t k = 0; k < words.size() && k < 12; ++k)
					list += fmt::format("{}{:#x}: {}", k ? ", " : "", words[k].second, words[k].first);
				text += fmt::format("[DCLF] material captures whose fields moved: {} (first vtable image+{:#x}); words moved {}; by vtable {}\n", ms.fieldsMoved,
					reinterpret_cast<std::uintptr_t>(ms.fieldsMovedVtable) - REL::Module::get().base(), list, classes);
			}
			ms = {};
		}
		if (auto& mb = s.materialBindings; mb.stats.requested || mb.stats.answered || mb.stats.versioned || !mb.inFlight.empty()) {
			std::size_t waiting = 0, holding = 0;
			Tables::ForEachBit(tables.usedMaterialBits, [&](std::uint32_t a_slot) {
				if (a_slot < s.lookups.materials.size() && s.lookups.materials[a_slot].key.first) {
					waiting += s.lookups.materials[a_slot].resolved ? 0 : 1;
					holding += a_slot < mb.held.size() && mb.held[a_slot] ? 1 : 0;
				}
			});
			const auto& bs = mb.stats;
			text += fmt::format(
				"[DCLF] material bindings (the scene work's): {} views requested, {} answered ({} rejected, {} stale, {} superseded by a move), {} "
				"served from the answers kept ({} kept); {} entries resolved, {} retired, {} resolved again for a moved view, {} changes versioned into "
				"the scene lane's lookups; pending now: {} views requested and not answered, {} used slots waiting, {} holding their previous view\n",
				bs.requested, bs.answered, bs.rejected, bs.stale, bs.superseded, bs.cached, mb.cache.size(), bs.resolved, bs.retired, bs.followed, bs.versioned,
				mb.inFlight.size(), waiting, holding);
			mb.stats = {};
		}
		if (auto& sb = s.sharedBindings; sb.stats.fixedPublished || sb.stats.projectedCaptures || sb.stats.shadowAdded || sb.stats.shadowRemoved ||
										 sb.stats.writtenShared || sb.stats.writtenMasks || sb.stats.writtenShadow || !sb.inFlight.empty()) {
			std::array<std::size_t, SharedBindings::kKinds> waitingByKind{};
			for (const auto& waitingView : sb.inFlight)
				for (std::uint32_t kind = 0; kind < SharedBindings::kKinds; ++kind)
					waitingByKind[kind] += (waitingView.second >> kind) & 1;
			std::size_t masksWaiting = 0;
			Tables::ForEachBit(tables.usedPipelineBits, [&](std::uint32_t a_slot) {
				if (a_slot < sb.masks.size() && sb.masks[a_slot].wanted && !sb.masks[a_slot].settled)
					++masksWaiting;
			});
			const auto& ss = sb.stats;
			std::string byKind;
			for (std::uint32_t kind = 0; kind < SharedBindings::kKinds; ++kind)
				byKind += fmt::format("; {}: {} views requested, {} answered ({} rejected), {} served from the answers kept, {} in flight now", SharedBindings::kKindNames[kind],
					ss.requested[kind], ss.answered[kind], ss.rejected[kind], ss.cached[kind], waitingByKind[kind]);
			text += fmt::format(
				"[DCLF] shared bindings (the scene work's): fixed (null, samplers) {} ({} taken); projected: {} captures taken, {} textures "
				"pending; masks: {} used waiting, {} passes holding the previous view, {} rows naming a view the frame does not hold{}; shadow "
				"textures: {} added, {} removed, {} in the index, {} pending; {} stale answers; changes written into the scene lane's lookups: "
				"shared {}, masks {}, shadow textures {}{}\n",
				sb.fixed ? "published" : "not published yet", ss.fixedPublished, ss.projectedCaptures, std::popcount(sb.projectedPending), masksWaiting,
				ss.masksHeld, ss.masksUnheld, ss.masksUnheld ? " <- MASK UNHELD" : "", ss.shadowAdded, ss.shadowRemoved, sb.shadowTextures.size(),
				sb.shadowPending, ss.stale, ss.writtenShared, ss.writtenMasks, ss.writtenShadow, byKind);
			sb.stats = {};
		}
		s.ComponentsReportText(Api::ReportPoint::SceneCoordinatorSegments, text);
		text += MirrorLines(s.mirror);
		text += MirrorReadLines(s);
		if (auto& r = s.referenceStats; r.pins || r.refused || r.properties || r.propertiesRefused) {
			text += fmt::format(
				"[DCLF] references: {} pins in the batches' captures; {} references made from pins, {} refused (no pin); "
				"{} tracked geometries' properties held anew, {} with no pin; {} record pins{}{}\n",
				r.pins, r.pinned, r.refused, r.properties, r.propertiesRefused, r.recordPins,
				r.propertiesRefused ? " <- UNPINNED PROPERTY; first: " : "", r.firstPropertyRefused);
			if (r.fadeNodes || r.fadeNodesRefused || r.fadeRootsUnowned)
				text += fmt::format(
					"[DCLF] fade node references: {} held anew from pins, {} with no pin ({} copied from a root owner, {} off the geometry's "
					"mirror chain, {} on it with no pin), {} tree or fade roots left unlisted for want of one (until a capture){}{}{}\n",
					r.fadeNodes, r.fadeNodesRefused, r.fadeNodesFromRoots, r.fadeNodesOffChain, r.fadeNodesMissing, r.fadeRootsUnowned,
					r.fadeNodesMissing ? " <- UNPINNED FADE NODE" : " <- OK",
					r.fadeNodeFirst.empty() ? "" : "; first without a pin or a root owner: ", r.fadeNodeFirst);
			r = {};
		}
		if (auto& l = s.leafStats; l.missing || l.rescheduled) {
			text += fmt::format("[DCLF] leaves: {} records written while the mirror held no records of the geometry, {} evaluated again when a capture named it\n",
				l.missing, l.rescheduled);
			l = {};
		}
		if (auto& f = s.recordFollowStats; f.records) {
			text += fmt::format("[DCLF] record changes: {} geometry, property and alpha records with a changed field, {} entries classified again for them\n",
				f.records, f.followed);
			f = {};
		}
		if (const auto c = SceneCapture::TakeCounters(); c.attaches || c.outOfWorld || c.materialsFreed || c.materialsUncounted)
			text += fmt::format(
				"[DCLF] scene capture: {} attaches in the world captured ({} records, {:.1f} us in all; {} on the main thread, {:.1f} us), {} out of the "
				"world left to their world attach; materials not read: {} freed{}, {} with count zero\n",
				c.attaches, c.records, static_cast<double>(c.ns) / 1000.0, c.mainThread, static_cast<double>(c.mainThreadNs) / 1000.0, c.outOfWorld, c.materialsFreed,
				c.materialsFreed ? " <- FREED MATERIAL" : "", c.materialsUncounted);
		if (s.subtreesUnmirrored || s.geometriesUnmirrored || s.categoryChildrenMissing) {
			text += fmt::format(
				"[DCLF] unmirrored (the coordinator's): {} category walk subtrees with a record missing, {} tracked geometries with no "
				"record, {} new category nodes with no record <- WRITE HOOK GAP\n",
				s.subtreesUnmirrored, s.geometriesUnmirrored, s.categoryChildrenMissing);
			s.subtreesUnmirrored = s.geometriesUnmirrored = s.categoryChildrenMissing = 0;
		}
		if (auto& t = delta; t.walks) {
			const double n = t.walks;
			t.switchCatchUps = Scene::Channels::Get().catchUps.exchange(0, std::memory_order_relaxed);
			const double catchUpUs = static_cast<double>(Scene::Channels::Get().catchUpNs.exchange(0, std::memory_order_relaxed)) / 1000.0 / n;
			text += fmt::format(
				"[DCLF] candidates: sun {} entries ({} indices, {} geometry rows), {} written in {} snapshots ({} again for a geometry moved "
				"from another entry); pooled snapshots: {} (+{} -{})\n",
				s.entryTable.index.size(), s.entryTable.nodes.size(), s.entryTable.geometryIndex.size(), std::exchange(s.entryTable.entriesWritten, 0), std::exchange(s.entryTable.snapshots, 0),
				std::exchange(s.entryTable.rowsTakenBack, 0), s.entryTable.pool.size(),
				std::exchange(s.entryTable.poolGrowths, 0), std::exchange(s.entryTable.poolTrimmed, 0));
			text += fmt::format("[DCLF] scene delta: {} walks ({} full), evaluated {:.0f}/frame (max {}; per-frame {:.0f}, of them {:.0f} kept by the light path and {:.0f} moved by it; pending {:.0f}, property {:.1f}, node {:.1f}, sun entry node {:.1f}, geometry {:.1f}), lapsed {:.0f}, {:.0f} live slots; events per frame: {:.1f} property, {:.1f} node; switches {:.2f}/frame selected another child, {:.2f} caught up by the render thread at ingestion ({:.2f} us/frame), {:.1f} entries classified again",
				t.walks, t.full, t.evaluated / n, t.evaluatedMax, t.perFrame / n, t.kept / n, t.moved / n, t.pending / n, t.property / n, t.node / n, t.roots / n,
				t.geometryDirty / n, t.restored / n, t.live / n, t.propertyEvents / n, t.nodeEvents / n,
				t.switchChanges / n, t.switchCatchUps / n, catchUpUs, t.switchReclassified / n);
			s.ComponentsReportText(Api::ReportPoint::SceneCoordinatorDelta, text);
			text += '\n';
			t = {};
		}
		return text;
	}

	void SceneView::Report(Scene::Coordinator& s, std::uint32_t a_sceneFrame)
	{
		// A frame in these lines means a walk.
		auto& ps = s.pumpStats;
		auto& stats = s.stats;
		{
			const std::uint32_t span = ps.any ? ps.lastFrame - ps.firstFrame + 1 : 0u;
			logger::info(
				"[DCLF] scene pump: {} passes over {} frames ({:.2f} a frame, at most {} in one, {} frames without one); {} whole ({} walks took the "
				"per-frame entries, {} their events alone), {} applying the events alone (DCLF not running), {} under a load screen; "
				"pass ms (avg/p95/max) {}; events a pass (p50/p95/max) {}; {} publications, {} passes changed nothing (none published); event to "
				"publication: ms (p50/p95/max) {}, frames (p50/p95/max) {}",
				ps.passes, span, span ? double(ps.passes) / double(span) : 0.0, ps.maxPassesInFrame, span > ps.framesWithPass ? span - ps.framesWithPass : 0u,
				ps.passes - ps.eventsOnly, ps.perFrameWalks, ps.eventWalks, ps.eventsOnly, ps.loading, Reports::Spread(ps.passMs),
				Reports::Percentiles(ps.passEvents), ps.published, ps.unchanged, Reports::Percentiles(ps.publishMs), Reports::Percentiles(ps.publishFrames));
			// A pass counts under every source it took. "none" is a burst's continuation.
			std::string bySource;
			for (std::size_t source = 0; source <= static_cast<std::size_t>(SceneWake::Count); ++source)
				if (ps.bySource[source])
					bySource += fmt::format("{}{} {}/{}", bySource.empty() ? "" : ", ", source < kSceneWakeNames.size() ? kSceneWakeNames[source] : "none", ps.bySource[source],
						ps.unchangedBySource[source]);
			logger::info("[DCLF] scene pump wakes by source (passes woken / of them changed nothing): {}", bySource.empty() ? "-" : bySource);
			std::string deferred;
			const auto held = TakeScenePassDeferred();
			for (std::size_t source = 0; source < held.size(); ++source)
				if (held[source])
					deferred += fmt::format("{}{} {}", deferred.empty() ? "" : ", ", kSceneWakeNames[source], held[source]);
			logger::info("[DCLF] scene pump pushes inside the frame's render, not woken (the frame's next pass takes them): {}",
				deferred.empty() ? "-" : deferred);
			Reports::LogLines(FanoutLine(s));
			Reports::LogLines(s.TakeAttachLine());
			Reports::LogLines(ParallelForLine());
			Reports::LogLines(Reports::ReleaseGuardLine());
			Reports::LogLines(Reports::LifetimeLine());
			s.ComponentsReportLines(Api::ReportPoint::SceneCoordinatorGates, a_sceneFrame);
		}
		const std::uint64_t wholePasses = ps.passes - ps.eventsOnly;
		const double fullPasses = std::max<double>(1.0, static_cast<double>(wholePasses));
		const double fullMs = ps.fullMs, fullMaxMs = ps.fullMaxMs;
		ps = {};
		{
			const auto set = s.TakeSetStats();
			const double commits = std::max<double>(static_cast<double>(set.commits), 1.0);
			logger::info(
				"[DCLF] DCLF set: {:.0f} members and {:.1f} bound objects waiting a frame ({:.1f} with some of their phases ready: whole-object claims) over {} commits; {} joined, {} left, {} evaluated ({} readiness events taking {} waiting ones again, {} members past a shrunk fit, {} "
				"resyncs), {} members bound again by the joins before the commit (kept when ready at it), {} publications; waiting for: {}{}{}; members patched by the accumulate phase {}{}; {} left the last commit's decision (LeaveSet: a rebind before this commit, a revocation after)",
				set.members / commits, set.waiting / commits, set.partial / commits, set.commits, set.joined, set.left, set.evaluated, set.readinessEvents, set.waitingRequeued, set.fitRequeued, set.resyncs, set.rebinding,
				set.publications, ReasonsText(set.waitingBy), set.firstWaiting.empty() ? "" : "; first: ", set.firstWaiting, set.patchedMember, set.patchedMember ? " <- SET PATCHED" : "", set.leftAfterCommit);
			s.ComponentsReportLines(Api::ReportPoint::SceneCoordinatorSet, a_sceneFrame);
			using Leave = Scene::Coordinator::LeaveCause;
			logger::info(
				"[DCLF] set leaves by cause: {} left; scene not built {}, no phase to take part in (freed, ineligible, phases off) {}, not bound (the joins "
				"dropped its membership) {}, waiting {} ({}), its layer partner or a phase of the whole object {}",
				set.left, set.LeftBy(Leave::NotBuilt), set.LeftBy(Leave::NoPhase), set.LeftBy(Leave::NotBound), set.LeftBy(Leave::Waiting), ReasonsText(set.leftWaiting),
				set.LeftBy(Leave::Other));
			// Claims are never taken back from a publication, so one it cannot draw is a defect.
			if (const auto [undrawn, first] = s.TakeUndrawnClaims(); undrawn)
				logger::warn("[DCLF] claims published that their records do not draw: {} (first: {}) <- UNDRAWN CLAIM", undrawn, first);
		}
		if (s.residentStats.frames) {
			const auto r = s.TakeResidentStats();
			const double rf = std::max<double>(static_cast<double>(r.frames), 1.0);
			logger::info("[DCLF] scene membership: {:.0f} objects bound a frame ({} frames); {} records queued, {} joined, {} failed ({} no record, {} a frame verdict, {} material or extras; {} waited for a material record), {} rewritten ({} kept their binding), {} released, {} layers or bases unpaired",
				r.resident / rf, r.frames, r.membershipQueued, r.joined, r.failed, r.failedBy[0], r.failedBy[1], r.failedBy[2], r.materialWaits, r.rewritten, r.membershipKept, r.released,
				r.layerUnpaired);
		}
		if (!Reports::FullStatistics()) {
			s.ResetTimes();
			return;
		}
		std::string ineligibleText;
		for (std::size_t i = 1; i < stats.ineligible.size(); ++i)
			if (stats.ineligible[i])
				ineligibleText += fmt::format(" {}={}", kIneligibleNames[i], stats.ineligible[i]);
		// By type byte: 5 BSMeshLODTriShape, 6 BSLODMultiIndexTriShape, 9-13 the others.
		std::string byType;
		for (std::size_t t = 0; t < stats.notTriShapeByType.size(); ++t)
			if (stats.notTriShapeByType[t])
				byType += fmt::format("{}{}:{}", byType.empty() ? "" : " ", t, stats.notTriShapeByType[t]);
		if (!byType.empty())
			ineligibleText += fmt::format(" (not a tri-shape by type: {})", byType);
		if (const auto& u = stats.unstableCauses; u[0] || u[1] || u[2])
			ineligibleText += fmt::format(" (unstable: {} mappable, {} refused, {} no source)", u[0], u[1], u[2]);
		std::string partText;
		if (Observe().profile) {
			for (std::size_t i = 0; i < stats.partMs.size(); ++i)
				partText += fmt::format("{}{} {:.3f}", partText.empty() ? "; by part (ms a pass): " : ", ", kBuildPartNames[i], stats.partMs[i] / fullPasses);
			for (std::size_t i = 0; i < stats.accumulatePartMs.size(); ++i)
				partText += fmt::format("{}{} {:.3f}", i ? ", " : "; accumulate by part: ", kBuildPartNames[i], stats.accumulatePartMs[i] / fullPasses);
		}
		Reports::LogLines(SceneLines(s));
		if (stats.projectedUV || stats.landBlend)
			logger::info("[DCLF] projected UV / terrain (the last pass): {} projected candidates, {} terrain candidates, projected textures {}", stats.projectedUV, stats.landBlend,
				Scene::Channels::Get().projectedPosted.Read() ? "captured" : "not seen yet");
		if (const auto [fading, fadingFrames] = s.TakeFadingDrawn(); fading)
			logger::info("[DCLF] fading: {} screen-door fading objects drawn by DCLF over {} frames", fading, fadingFrames);
		s.ComponentsReportLines(Api::ReportPoint::SceneCoordinatorLastPass, a_sceneFrame);
		logger::info("[DCLF] derived cache (the last pass): {} served; slots alive {} geometries / {} pipelines / {} materials, {} swept, {} geometries refreshed in place ({} for moved buffers), {} slot violations{}",
			stats.derivedHits,
			stats.geometriesAlive, stats.pipelinesAlive, stats.materialsAlive, stats.slotsSwept, stats.geometriesRefreshed, stats.geometriesRelocated,
			stats.slotViolations, stats.slotViolations ? " <- SLOT VIOLATION" : "");
		if (const auto admitted = std::exchange(stats.rootAdmitted, 0))
			logger::info("[DCLF] object LOD shapes without the LOD flags (DynDOLOD's tree LOD and passthru shapes): {} records written since the last report", admitted);
		{
			std::string techniques;
			for (std::size_t t = 0; t < stats.techniqueRejects.size(); ++t) {
				if (!stats.techniqueRejects[t])
					continue;
				techniques += fmt::format("{}{}({})={}", techniques.empty() ? "" : " ", LightingTechniqueName(static_cast<std::uint32_t>(t)), t, stats.techniqueRejects[t]);
			}
			if (!techniques.empty())
				logger::info("[DCLF] left native by technique: {}", techniques);
		}
		logger::info("[DCLF] materials (the last pass): {} evaluated; the scene work's last pass: {} captured ({} records rewritten, {} materials held for another evaluation), {} signature samples; slots {} alive (+{} retired on last reference, {} of them a member's)",
			stats.materialsEvaluated, stats.materialWrites, stats.materialsRewritten, stats.materialsHeld,
			stats.frameMaterialSamples,
			stats.materialCacheEntries, stats.materialCacheEvicted, stats.materialEvictedMember);
		logger::info("[DCLF] tracked {} under {} category nodes: {} objects, {} geometries, {} pipelines, {} materials; left native:{}; events +{} -{} ({} geometries moved), validation drops {}{}{}",
			stats.tracked, stats.categoryNodes, stats.objects, stats.geometries, stats.pipelines, stats.materials, ineligibleText,
			stats.attachedEvents, stats.detachedEvents, stats.detachMoves, stats.validationDrops, stats.validationDrops ? " <- DETACH" : "", partText);
		{
			// What only the coordinator's references keep alive.
			SoleHolds geometries, properties, sources, fadeNodes, takenPins, takenNodes, renderRoots;
			for (const auto& [key, entry] : s.tracked) {
				geometries.Add(entry.geometry.get());
				properties.Add(entry.property.get());
				properties.Add(entry.layerProperty.get());
				sources.Add(entry.sourceRef.get());
				fadeNodes.Add(entry.fadeNodeRef.get());
			}
			if (const auto& taken = s.categoryTaken) {
				for (const auto& pin : taken->pins)
					takenPins.Add(pin.get());
				for (const auto& node : taken->held)
					takenNodes.Add(node.get());
			}
			for (const auto& [key, root] : s.alwaysRenderRoots)
				renderRoots.Add(root.root.get());
			logger::info("[DCLF] coordinator references: {}; {}; {}; {}; the applied category capture's {}, {}; {}", geometries.Text("tracked geometries"),
				properties.Text("properties"), sources.Text("source nodes"), fadeNodes.Text("fade nodes"), takenPins.Text("pins"), takenNodes.Text("category nodes"),
				renderRoots.Text("portal roots"));
		}
		const auto posted = Scene::FrameView::Get().pipelinesPosted.exchange(0, std::memory_order_relaxed);
		if (const auto posts = s.TakeConstantsPostStats(); posted || posts.techniquesEvaluated || posts.stale)
			logger::info(
				"[DCLF] frame evaluations published: {} pipeline blocks posted, {} applied, {} dropped; technique rows (the coordinator's): "
				"{} evaluated, {} written, the inputs moved {} times; material records: the scene work's, none posted",
				posted, posts.pipelinesApplied, posts.stale, posts.techniquesEvaluated, posts.techniquesWritten, posts.techniqueInputsMoved);
		if (const auto publication = s.TakeTablesPublication(); publication.published) {
			logger::info("[DCLF] tables published: {} snapshots ({} written again, {} made, pool {}, {} free ones let go of), {:.3f} ms each on the coordinator (max {:.3f}), one per pass that changed something; lookups with them: {} copied ({} chunks written again since, {:.3f} ms a copy, max {:.3f}), {} the last copy shared again (unchanged)",
				publication.published, publication.reused, publication.made, publication.pool, publication.trimmed, publication.ms / publication.published, publication.maxMs,
				publication.lookupsCopied, publication.lookupsChunks, publication.lookupsMs / std::max<std::uint64_t>(publication.lookupsCopied, 1), publication.lookupsMaxMs,
				publication.lookupsShared);
			const double n = double(publication.published);
			logger::info(
				"[DCLF] tables replay: {:.1f} of {:.0f} object slots, {:.1f} of {:.0f} geometry slots and {:.1f} of {:.0f} material records written a "
				"publication, {}/{} copied whole; {}; the rest copied whole {:.3f} ms",
				publication.objectsReplayed / n, publication.objectSlots / n, publication.geometriesReplayed / n, publication.geometrySlots / n,
				publication.materialsReplayed / n, publication.materialSlots / n, publication.wholeCopies, publication.geometryWholeCopies, FamiliesKept(publication.familiesKept),
				publication.restMs / n);
			logger::info("[DCLF] retirement (6e E3: nothing freed while a publication names it): {}", s.TakeRetirementReport());
		}
		{
			std::string sceneParts;
			double covered = 0.0;
			for (std::size_t i = 0; i < stats.scenePartMs.size(); ++i) {
				covered += ScenePartNested(i) ? 0.0 : stats.scenePartMs[i];
				if (stats.scenePartMs[i] > 0.0)
					sceneParts += fmt::format("{}{} {:.3f} (max {:.2f})", sceneParts.empty() ? "" : ", ", kScenePartNames[i], stats.scenePartMs[i] / fullPasses, stats.scenePartMaxMs[i]);
			}
			logger::info("[DCLF] scene pass CPU (the coordinator's, per whole pass): {:.3f} ms (max {:.3f}) over {} passes; by part: {}; other {:.3f}", fullMs / fullPasses,
				fullMaxMs, wholePasses, sceneParts, (fullMs - covered) / fullPasses);
			static constexpr std::array<const char*, 8> kTraitNames{ "face", "actor", "skin", "animated shading", "moves", "root moves", "?", "?" };
			std::string traits;
			for (std::size_t i = 0; i < stats.lightByTrait.size(); ++i)
				if (stats.lightByTrait[i])
					traits += fmt::format("{}{} {:.0f}", traits.empty() ? "" : ", ", kTraitNames[i], stats.lightByTrait[i] / fullPasses);
			logger::info(
				"[DCLF] scene tables' light path per pass: kept by trait: {}; movers listed for the frame values {:.0f} ({:.0f} move events), kept skins {:.0f}; "
				"the per-frame set looked up again on {} of {} passes",
				traits.empty() ? "-" : traits, stats.lightPlaced / fullPasses, stats.moveEvents / fullPasses,
				stats.lightSkins / fullPasses, stats.perFrameRelookups, wholePasses);
			if (stats.hiddenEvents)
				logger::info(
					"[DCLF] frame verdicts per pass: {:.0f} hidden events, {:.0f} actor verdicts taken again for one, {:.1f} entries classified again "
					"({} events announced again at a newer frame capture)",
					stats.hiddenEvents / fullPasses, stats.verdictsChecked / fullPasses, stats.hiddenRetaken / fullPasses,
					stats.hiddenAheadAnnounced);
			Reports::LogLines(PlacementLine(s));
			if (Observe().profile) {
				std::string kinds;
				for (std::size_t i = 0; i < stats.evaluateKindMs.size(); ++i)
					kinds += fmt::format("{}{} {:.0f} entries {:.3f} ms", kinds.empty() ? "" : ", ", kEvaluateKindNames[i], stats.evaluateKindCount[i] / fullPasses,
						stats.evaluateKindMs[i] / fullPasses);
				logger::info("[DCLF] scene tables' first evaluation round per pass, by entry: {}", kinds);
			}
		}
		{
			std::string rejects;
			for (std::size_t r = 1; r < stats.shadowRejects.size(); ++r)
				if (stats.shadowRejects[r])
					rejects += fmt::format(" {}={}", ShadowRejectName(static_cast<ShadowReject>(r)), stats.shadowRejects[r]);
			logger::info("[DCLF] shadow casters (the last pass): {} of {} records would be drawn into a shadow map; not casters:{}", stats.shadowCasters, stats.objects,
				rejects.empty() ? " none" : rejects);
		}
		s.ResetTimes();
	}
}

namespace DCLF::Reports
{
	void ScenePassEnd(Scene::Coordinator& a_store, std::uint32_t a_sceneFrame)
	{
		// Passes run one at a time, so the clock needs no lock.
		static Crossing crossing;
		if (crossing.Due(a_sceneFrame))
			Diagnostics::SceneView::Report(a_store, a_sceneFrame);
	}
}
