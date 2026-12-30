#include "Draws.h"
#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Extensions/ShadowViews.h"

namespace SceneRenderer
{
	std::string IndirectDraws::AsyncReport()
	{
		std::string text;
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWorkWriteBack, text);
		text += VisibilityReport();
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWorkViews, text);
		text += ForwardReport();
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWorkForward, text);
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWork, text);
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWorkFamilies, text);
		if (auto line = DCLF::Reports::FrameValuesLine(); !line.empty())
			text += line + "\n";
		if (auto line = DCLF::Reports::FrameDataLine(); !line.empty())
			text += line + "\n";
		// Steady while the scene's bindings are, so a growing count is a range never replaced.
		if (impl->scene) {
			const auto content = impl->scene->content.TakeCounts();
			text += fmt::format("[DCLF] content owners: {} ranges naming descriptors, {} owners; {} snapshots made since the last report\n", content.ranges,
				content.owners, content.snapshotsMade);
		}
		text += impl->RevisionReport();
		text += impl->SnapshotReport();
		static constexpr const char* kNames[3] = { "colour", "zprepass", "shadow" };
		for (std::size_t i = 0; i < stats.async.size(); ++i) {
			auto& a = stats.async[i];
			if (!a.used)
				continue;
			text += fmt::format("[DCLF] {} epochs: {} committed the payload built ahead with their publication\n", kNames[i], a.used);
			a = {};
		}
		return text;
	}
}
