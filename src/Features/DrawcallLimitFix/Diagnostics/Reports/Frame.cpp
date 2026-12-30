// The report at Present: culling always, the rest with CS_DCLF_STATS.

#include "Draws.h"
#include "Engine.h"
#include "Scene.h"
#include "SceneRenderer/Observe/ReportSchedule.h"

#include <algorithm>

#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsView.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneView.h"
#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"
#include "SceneRenderer/Render/Resources/SceneBuffers.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/Gpu/BuildExecutor.h"
#include "SceneRenderer/Gpu/GpuResources.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Settings/Switches.h"
#include "SceneRenderer/Settings/Toggles.h"

namespace DCLF::Reports
{
	void RenderThread(std::uint32_t a_frame)
	{
		Extensions::ReportLinesAt(Api::ReportPoint::RenderThread, a_frame);
		if (!Due(a_frame))
			return;
		Extensions::ReportLinesAt(Api::ReportPoint::OwnedRoots, a_frame);
		LogLines(CpuPipelineLine());
		const auto& draws = IndirectDraws::Get().GetStats();
		const auto faults = IndirectDraws::Get().TakeCountedFaults();
		const auto counted = [&](std::uint32_t a_word) { return draws.counts[a_word]; };
		const std::uint32_t drawn = counted(Draws::kCountDrawnWord), tested = counted(Draws::kCountTestedWord);
		if (drawn || tested) {
			const std::uint32_t culled = counted(Draws::kCountCulledWord), occluded = counted(Draws::kCountOccludedWord), rejected = culled + occluded;
			logger::info("[DCLF] culling: {} draws written, {} of {} tested were rejected ({:.1f}%: {} outside the frustum, {} occluded)",
				drawn, rejected, tested, tested ? 100.0 * rejected / tested : 0.0, culled, occluded);
			if (const auto retests = counted(Draws::kCountRetestsWord))
				logger::info("[DCLF] two-phase culling: phase 2 ran over the {} inputs phase 1 left to retest, and wrote {} depth draws", retests,
					counted(Draws::kCountDrawnPhaseTwoWord));
			const auto* impl = Diagnostics::DrawsView::Find();
			const auto* scene = impl ? impl->scene.get() : nullptr;
			if (const auto numbered = counted(Draws::kCountFoliageNumbersWord))
				logger::info("[DCLF] foliage IDs: {} draws numbered, {} pose groups of {}, {} objects drawn as before for want of room; {} pixels lit from IDs, {} of draws not lit so",
					numbered, counted(Draws::kCountFoliagePoseGroupsWord), scene && scene->foliage ? Draws::NamedUnits(impl->Adopted(), scene->foliage->posed) : 0,
					counted(Draws::kCountFoliageRasterWord), counted(Draws::kCountFoliagePixelsWord), counted(Draws::kCountFoliageUnlitWord));
			if (scene && scene->pool)
				logger::info("[DCLF] index pool: {} indices held of {} ({:.0f} of {:.0f} MB)", scene->pool->indicesHeld,
					Draws::NamedUnits(impl->Adopted(), scene->pool->indices), scene->pool->indicesHeld * 2.0 / 1048576.0,
					Draws::NamedUnits(impl->Adopted(), scene->pool->indices) * 2.0 / 1048576.0);
		}
		// Every colour run since the last report.
		if (faults.foliageBadIds)
			logger::error("[DCLF] foliage IDs: {} pixels name no draw or vertex, one of them {:08X} {:08X} of {} draws, its draw with {} vertices", faults.foliageBadIds,
				faults.foliageBadId[0], faults.foliageBadId[1], faults.foliageBadId[2], faults.foliageBadId[3]);
		if (faults.unplannedDraws || faults.bucketOverflow)
			logger::warn("[DCLF] plain buckets: {} colour draws without a bucket, {} past their bucket's capacity <- BUCKET DROP", faults.unplannedDraws, faults.bucketOverflow);
		if (faults.deferredDropped)
			logger::warn("[DCLF] deferred ranges: {} draws dropped (no bucket or no room) <- DEFERRED DROP", faults.deferredDropped);
		logger::info("[DCLF] {}", GpuTextures::Get().DescribeFailures());
		auto& timing = FrameDriver::Get().ReportCounters().timing;
		if (!FullStatistics()) {
			timing = {};
			return;
		}
		// One ticket per game update. Renders of a repeated snapshot reuse it, and an update no frame rendered retires it unused.
		const auto tickets = FrameDriver::Get().TakeTicketCounts();
		logger::info(
			"[DCLF] frame-start tickets: {} made, {} retired unused, {} renders whose ticket's "
			"scene was not adopted yet (they drew the scene adopted before), {} scenes handed on from a ticket no render took; of the scenes a retired ticket never handed "
			"on, {} went back to the post and {} were let go for a newer one",
			tickets.made, tickets.unrendered, tickets.unpaired, tickets.carried, tickets.returned, tickets.released);
		// Only the frame's own state. The coordinator logs the scene's from its pass.
		const double frames = std::max(1u, timing.frames);
		const auto& shaders = ShaderPrograms::Get().GetStats();
		logger::info("[DCLF] SPIR-V programs: {} requested, {} ready ({} stages from cache), {} failed", shaders.requested, shaders.ready, shaders.fromCache, shaders.failed);
		// Queue waits are what hold a disk cache hit for seconds after a load.
		const auto pump = TakeBuildPumpStats();
		const auto kind = [](const BuildPumpStats::Kind& a_kind) {
			return fmt::format("{} tasks, queued p50 {:.0f} ms p95 {:.0f} max {:.0f}, ran p50 {:.1f} ms p95 {:.1f} max {:.0f} ({:.0f} ms in all)", a_kind.tasks, a_kind.wait.p50,
				a_kind.wait.p95, a_kind.wait.max, a_kind.run.p50, a_kind.run.p95, a_kind.run.max, a_kind.run.total);
		};
		if (std::ranges::any_of(pump.kinds, [](const auto& a_kind) { return a_kind.tasks != 0; }))
			logger::info(
				"[DCLF] build pump ({} foreground and {} background at once, at most {} running and {} queued): shader stages {}; pipeline builds {}; "
				"a reload's {}; background builds {}",
				pump.width, pump.backgroundWidth, pump.peakRunning, pump.deepest, kind(pump.kinds[0]), kind(pump.kinds[1]), kind(pump.kinds[2]), kind(pump.kinds[3]));
		const auto& indirect = DrawPipelines::Get().GetStats();
		const auto failed = [](std::uint32_t a_count) { return a_count ? fmt::format("{} failed <- FAILED", a_count) : std::string("0 failed"); };
		std::string familyLanes;
		for (std::size_t d = 0; d < indirect.drawFamilies.size(); ++d)
			if (const auto& family = indirect.drawFamilies[d]; family.ready || family.failed)
				familyLanes += fmt::format("; {}: {} built, {}", Extensions::DrawFamilies()[d].program.label, family.ready, failed(family.failed));
		logger::info(
			"[DCLF] pipelines: main {} built, {} held, {}; the scene waited for {} keys in play ({:.1f} ms longest); shadow {} built, {}; forward {} built, {}{}",
			indirect.main.ready, indirect.resident, failed(indirect.main.failed), indirect.waits, indirect.waitLongestMs, indirect.shadow.ready, failed(indirect.shadow.failed),
			indirect.forward.ready, failed(indirect.forward.failed), familyLanes);
		const auto& textures = GpuTextures::Get().GetStats();
		logger::info("[DCLF] indirect draws (last frame): {} candidates built from {} material rows; {:.1f} MB written by the build (the delta: the payload parts' versions), {:.3f} ms CPU; {} epochs, {} not ready; textures {} live in {} registry slots, {} cleanup pending, {} samplers; imports: {} made off the render thread; requests (the scene work's): {} answered, {} not answered yet",
			draws.drawn, draws.records, draws.uploadBytes / 1048576.0,
			draws.cpuMs, draws.epochs, draws.notReady, textures.cached, textures.registrySlots, textures.cleanupPending,
			textures.samplers, textures.importedAsync,
			textures.requestsAnswered, textures.requestsPending);
		if (auto times = GpuTextures::Get().TakeImportTimes(); times.queuedMax > 0 || times.answerMax > 0) {
			std::string slow;
			for (const auto& text : times.slowest)
				slow += (slow.empty() ? "; the slowest: " : "; ") + text;
			logger::info("[DCLF] texture imports: a request queued at most {:.0f} ms, an answer took at most {:.0f} ms{}", times.queuedMax, times.answerMax, slow);
		}
		if (draws.frameTexturesMissing) {
			std::string registers;
			for (std::uint32_t t = 0; t < 128; ++t)
				if ((draws.frameTexturesMissingRegisters[t >> 6] >> (t & 63)) & 1)
					registers += fmt::format(" t{}", t);
			logger::warn("[DCLF] frame textures (last colour epoch): {} reads of registers the commit could not resolve, which read zero:{}", draws.frameTexturesMissing, registers);
		}
		if (draws.commitEpochs) {
			std::string commitParts;
			for (std::size_t i = 0; i < kCommitPartNames.size(); ++i)
				commitParts += fmt::format("{}{} {:.1f}", commitParts.empty() ? "" : ", ", kCommitPartNames[i], draws.commitUs[i] / draws.commitEpochs);
			logger::info("[DCLF] main epoch commit on the render thread, us per epoch over {} epochs: {}", draws.commitEpochs, commitParts);
			IndirectDraws::Get().ResetCommitTimings();
		}
		LogLines(IndirectDraws::Get().AsyncReport() + Diagnostics::SceneView::FrameLines());
		{
			const auto& shadow = IndirectDraws::Get().GetShadowStats();
			std::string notReadyReasons;
			for (std::size_t r = 0; r < shadow.notReadyReasons.size(); ++r)
				if (shadow.notReadyReasons[r])
					notReadyReasons += fmt::format(" {}={}", kShadowNotReadyNames[r], shadow.notReadyReasons[r]);
			logger::info("[DCLF] shadow views: {} captured, {} drawn in {} epochs, {} not ready ({}); last mode {} inputs ({} without a pipeline, {} without a texture), {} records; CPU {:.3f} ms per frame ({:.3f} capturing)",
				shadow.views, shadow.viewsDrawn, shadow.epochs, shadow.notReady, notReadyReasons.empty() ? "-" : notReadyReasons.c_str() + 1, shadow.inputs, shadow.deferredPipelines,
				shadow.skippedTexture, shadow.records, (shadow.cpuMs + shadow.captureMs) / frames, shadow.captureMs / frames);
			if (shadow.views)
				LogLines(IndirectDraws::Get().ShadowCapabilityReport());
			logger::info("[DCLF] shadow views by the set: the set's casters {} / {} / {} (plain / clamped / paraboloid, last epoch); {} members a shadow build could not draw{}{}; {} face regions uploaded",
				shadow.casters[0], shadow.casters[1], shadow.casters[2], shadow.setWaiting, shadow.setWaiting ? " <- SET SHADOW" : "",
				shadow.setWaitingFirst.empty() ? "" : " (first: " + shadow.setWaitingFirst + ")", shadow.faceUploads);
			IndirectDraws::Get().ResetShadowStats();
		}
		if (draws.residentInputs || draws.residentResyncs)
			logger::info(
				"[DCLF] persistent draws (last frame, colour): {} kept inputs, {} sequences, {} not drawable; since the start {} region "
				"versions uploaded, {} resyncs (log {}, shrunk {}, fit {}), {} decal count moves",
				draws.residentInputs, draws.residentDraws, draws.residentUndrawable, draws.residentEpochs, draws.residentResyncs,
				draws.residentResyncBy[0], draws.residentResyncBy[1], draws.residentResyncBy[2], draws.residentDecalRetakes);
		logger::info("[DCLF] leases on the game's buffers: {}", GpuResources::Leases());
		logger::info(
			"[DCLF] render thread scene CPU per frame: Present {:.3f} ms; BeforeShadowMaps' views {:.3f} "
			"(max {:.3f}); EarlyPrepass's posts and material serving {:.3f} (max {:.3f})",
			timing.eventsMs / frames, timing.sceneMs / frames, timing.sceneMaxMs, timing.buildMs / frames, timing.buildMaxMs);
		const auto installs = Scene::FrameView::Get().TakePublicationStats();
		logger::info(
			"[DCLF] scene publications (installed with their snapshot): {} installed ({} skipped past by the builder), {} frames whose snapshot brought "
			"no newer one",
			installs.installed, installs.skipped, installs.kept);
		Extensions::ReportLinesAt(Api::ReportPoint::Statistics, a_frame);
		timing = {};
	}
}
