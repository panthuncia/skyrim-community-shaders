#include "Scene.h"

#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneObservers.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Scene/Coordinator/Internal.h"

namespace DCLF::Diagnostics
{
	std::string SceneView::WaitingText(const Scene::Coordinator& s)
	{
		std::array<std::uint32_t, SceneRenderer::kSetWaitReasons> counts{};
		std::string first;
		for (const std::uint32_t slot : s.setWaiting) {
			if (slot >= s.setWaitingMark.size() || !s.setWaitingMark[slot] || slot >= s.setWaitWhy.size())
				continue;
			const std::size_t why = (std::min<std::size_t>)(s.setWaitWhy[slot], counts.size() - 1);
			++counts[why];
			if (const auto* geometry = first.empty() && slot < s.tables.objectGeometry.size() ? s.tables.objectGeometry[slot] : nullptr)
				first = fmt::format("; first '{}' (slot {}, {})", s.NameOf(geometry), slot, SceneRenderer::kSetWaits[why].name);
		}
		std::string text;
		for (std::size_t why = 0; why < counts.size(); ++why)
			if (counts[why])
				text += fmt::format("{}{} {}", text.empty() ? "" : ", ", SceneRenderer::kSetWaits[why].name, counts[why]);
		return text.empty() ? "nothing" : text + first;
	}

	std::string SceneView::HeldVersionsLine(const Scene::Coordinator& s)
	{
		std::vector<const SceneTables*> held;
		for (const auto& pooled : s.tablesPool)
			if (pooled.use_count() > 1 && pooled != s.publishedTables)
				held.push_back(pooled.get());
		if (held.empty())
			return {};
		std::ranges::sort(held, {}, &SceneTables::publishedSequence);
		auto text = fmt::format("[DCLF] retirement: publication {}, {} older snapshots held", s.publicationSequence, held.size());
		for (std::size_t i = 0; i < held.size() && i < 3; ++i)
			if (const auto* holds = held[i]->holds)
				text += fmt::format("; {} by: {}", held[i]->publishedSequence, ::Snapshot::VersionHolds::Describe(*holds));
		return text;
	}

	std::string SceneView::DefectLines(Scene::Coordinator& s)
	{
		std::string text;
		const auto mark = [&](std::uint64_t a_count, const char* a_what, const char* a_marker, const std::string& a_first = {}) {
			if (a_count)
				text += fmt::format("[DCLF] {} {} <- {}{}{}\n", a_count, a_what, a_marker, a_first.empty() ? "" : "; first: ", a_first);
		};
		auto& m = s.mirror;
		mark(std::exchange(m.evictions, 0), "mirror records named by an attach out of the world, which left it by no detach a hook saw", "MIRROR EVICTED",
			std::exchange(m.firstEviction, {}));
		const auto d = std::exchange(s.defects, {});
		mark(d.materialsUncovered, "material records the port does not cover", "MATERIAL PORT");
		mark(d.masksUnheld, "rows naming a shadow mask the frame does not hold", "MASK UNHELD");
		mark(d.propertiesUnpinned, "tracked geometries' properties with no pin", "UNPINNED PROPERTY", d.firstProperty);
		mark(d.fadeNodesUnpinned, "fade nodes on their geometry's chain with no pin", "UNPINNED FADE NODE", d.firstFadeNode);
		mark(SceneCapture::TakeMaterialsFreed(), "materials not read, as the game had freed them", "FREED MATERIAL");
		if (d.subtreesUnmirrored || d.geometriesUnmirrored || d.categoryChildrenMissing)
			text += fmt::format("[DCLF] no mirror record: {} category walk subtrees, {} tracked geometries, {} new category nodes <- WRITE HOOK GAP\n",
				d.subtreesUnmirrored, d.geometriesUnmirrored, d.categoryChildrenMissing);
		mark(d.slotViolations, "bound objects whose slots are not alive", "SLOT VIOLATION");
		mark(d.validationDrops, "geometries tracked under a category node they had left", "DETACH");
		mark(d.patchedMembers, "members bound again in place", "SET PATCHED");
		return text + TakeMirrorParityLines();
	}

	void SceneView::Report(Scene::Coordinator& s, std::uint32_t a_sceneFrame)
	{
		const auto p = std::exchange(s.pumpStats, {});
		const auto& stats = s.stats;
		logger::info("[DCLF] scene pump: {} passes over {} frames, {} changed nothing, {} publications; {:.3f} ms a pass (max {:.3f})", p.passes,
			p.passes ? a_sceneFrame - p.firstFrame + 1 : 0u, p.unchanged, p.published, p.ms / (std::max<std::uint64_t>)(p.passes, 1), p.maxMs);
		std::string native;
		for (std::size_t i = 1; i < stats.ineligible.size(); ++i)
			if (stats.ineligible[i])
				native += fmt::format(" {}={}", kIneligibleNames[i], stats.ineligible[i]);
		logger::info("[DCLF] tracked {} under {} category nodes: {} objects, {} geometries, {} pipelines, {} materials; left native:{}; {} members, waiting for: {}",
			stats.tracked, stats.categoryNodes, stats.objects, stats.geometries, stats.pipelines, stats.materials, native, s.setMemberSlot.size(), WaitingText(s));
		Reports::LogLines(Reports::ReleaseGuardLine());
		Reports::LogLines(Reports::LifetimeLine());
		s.ComponentsReportLines(Api::ReportPoint::SceneCoordinatorGates, a_sceneFrame);
		// Claims are never taken back from a publication, so one it cannot draw is a defect.
		if (const auto undrawn = std::exchange(s.undrawnClaims, 0))
			logger::warn("[DCLF] claims published that their records do not draw: {} (first: {}) <- UNDRAWN CLAIM", undrawn, std::exchange(s.undrawnFirst, {}));
		if (!Reports::FullStatistics())
			return;
		Reports::LogLines(DefectLines(s));
		std::string segments;
		s.ComponentsReportText(Api::ReportPoint::SceneCoordinatorSegments, segments);
		Reports::LogLines(segments);
		s.ComponentsReportLines(Api::ReportPoint::SceneCoordinatorLastPass, a_sceneFrame);
		Reports::LogLines(HeldVersionsLine(s));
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
