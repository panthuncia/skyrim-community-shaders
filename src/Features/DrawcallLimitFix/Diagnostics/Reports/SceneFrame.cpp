#include "Scene.h"

#include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Observe/SoleHolds.h"
#include "SceneRenderer/Scene/Coordinator/Internal.h"

namespace DCLF::Diagnostics
{
	std::string SceneView::FrameLines()
	{
		auto& f = Scene::FrameView::Get();
		std::string text;
		if (auto& g = f.geometryStats; g.frames) {
			text += fmt::format("[DCLF] pipeline constants: {:.2f} full geometry evaluations and {:.2f} frame samples a frame, {:.1f} pipelines changed, frame lighting changed {:.2f}\n",
				static_cast<double>(g.full) / g.frames, static_cast<double>(g.samples) / g.frames, static_cast<double>(g.changed) / g.frames,
				static_cast<double>(g.lightingVersions) / g.frames);
			g = {};
		}
		if (f.shadingFrames) {
			auto& ss = Scene::Coordinator::Get().shadingStats;
			const double frames = static_cast<double>(std::exchange(f.shadingFrames, 0));
			text += fmt::format(
				"[DCLF] shading (sampled at the frame's start for the slots its events name): {:.1f} LOD fade events, {:.1f} emittance events, {:.1f} "
				"named a frame\n",
				static_cast<double>(ss.lodFadeEvents) / frames, static_cast<double>(ss.emittanceEvents) / frames, static_cast<double>(ss.resampled) / frames);
			ss = {};
		}
		Extensions::ReportTextAt(Api::ReportPoint::SceneFrame, text);
		return text;
	}

	std::string SceneView::CaptureLines()
	{
		auto& f = Scene::FrameView::Get();
		if (!f.captureFrames)
			return {};
		auto text = fmt::format(
			"[DCLF] frame capture: game half {:.1f} us/frame for the globals, {:.1f} us/frame for the categories ({} captures made; {} subtrees the "
			"mirror lacked captured, {} records)\n",
			static_cast<double>(f.captureNs) / 1000.0 / f.captureFrames, static_cast<double>(f.categoryCaptureNs) / 1000.0 / f.captureFrames, f.categoryCapturesMade,
			f.categoryMirrorCaptures, f.categoryMirrorRecords);
		f.captureNs = f.categoryCaptureNs = f.categoryCapturesMade = f.captureFrames = 0;
		f.categoryMirrorCaptures = f.categoryMirrorRecords = 0;
		// What only the held captures keep alive.
		const auto& held = f.categoryCapturesHeld;
		SoleHolds pins, nodes, roots;
		for (const auto& capture : held) {
			for (const auto& pin : capture->pins)
				pins.Add(pin.get());
			for (const auto& node : capture->held)
				nodes.Add(node.get());
			for (const auto& [key, root] : capture->roots)
				roots.Add(root.root.get());
		}
		return text + fmt::format("[DCLF] category captures held: {} (generations {}..{}); {}; {}; {}\n", held.size(), held.empty() ? 0 : held.front()->generation,
						  held.empty() ? 0 : held.back()->generation, pins.Text("pins"), nodes.Text("category nodes"), roots.Text("roots"));
	}
}

namespace DCLF::Reports
{
	void GateReleases(std::uint32_t a_frame)
	{
		static Crossing crossing;
		if (!crossing.Due(a_frame))
			return;
		LogLines(Diagnostics::SceneView::CaptureLines());
		Extensions::ReportLinesAt(Api::ReportPoint::GateReleases, a_frame);
	}
}
