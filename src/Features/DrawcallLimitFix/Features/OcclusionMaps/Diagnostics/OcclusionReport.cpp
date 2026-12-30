#include "Features/DrawcallLimitFix/Features/OcclusionMaps/OcclusionMaps.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/IndirectDraws.h"

namespace DCLF::Features::OcclusionMaps
{
	namespace
	{
		void Lines(std::uint32_t)
		{
			// The shadow counters are reset right after this point (Reports::Stats).
			const auto& shadow = IndirectDraws::Get().GetShadowStats();
			const auto empty = FrameDriver::Get().TakeOcclusionEmpty();
			for (std::uint32_t v = 0; v < kOcclusionViews; ++v)
				if (shadow.occlusionDrawn[v] || shadow.occlusionNotReady[v] || empty[v])
					logger::info(
						"[DCLF] {} occlusion: DCLF drew {} maps in the shadow epoch, {} taken it could not draw, {} left empty",
						Extensions::OcclusionMapOf(v).report, shadow.occlusionDrawn[v], shadow.occlusionNotReady[v], empty[v]);
			if (shadow.occlusionEpochs)
				logger::info("[DCLF] occlusion maps: in {} shadow epochs, render thread {:.3f} ms per epoch (their latches)", shadow.occlusionEpochs,
					shadow.occlusionMs / shadow.occlusionEpochs);
		}
	}

	void RegisterReport(Api::InstallContext& a_context)
	{
		a_context.RegisterReportLines({ .name = "occlusion maps", .point = Api::ReportPoint::ShadowViews, .lines = &Lines });
	}
}
