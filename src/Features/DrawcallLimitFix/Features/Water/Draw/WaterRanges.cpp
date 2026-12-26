// DCLF's water at the main pass's mask and water batches: one deferred range each of what this frame's colour commit culled
// (SceneRenderer/Render/Passes/DeferredRanges.cpp), range 0 the mask and range 1 the surface. WaterBatches.cpp reaches them first at each batch.
// - The batch takes the range (Draws::TakeCpuRange or Draws::TakeGpuRange) for its run, and the water family's anchor pass draws it in
//   the stage that holds the batch: deferred+water, under water the sun stage for the surface.
// - Geometry group 10's batch, just before the water batch, reaches neither. Its water (the wading surface) is the water family's, before DCLF's surface.

// Main/Resources.h first: volk must precede every Vulkan header of the translation unit.
#include "Features/DrawcallLimitFix/Features/Water/Draw/WaterDraw.h"
#include "Features/DrawcallLimitFix/Features/Water/Water.h"
#include "SceneRenderer/Extensions/DeferredRanges.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Passes/DeferredRanges.h"
#include "Utils/Zones.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/FrameAnchors.h"

#include <cstdint>
#include <string>
#include <utility>

namespace DCLF::Features::Water::Indirect
{
	void RegisterReport(Api::InstallContext& a_context)
	{
		a_context.RegisterReportLines({ .name = "water ranges", .point = Api::ReportPoint::AsyncWorkForward, .text = [](std::string& a_text) { a_text += Draws::TakeGpuRangeReport(); } });
	}

	bool MaskBatchWanted()
	{
		return FrameAnchors::IsRenderOwner() && Extensions::DeferredRanges()[0].taken;
	}

	void ReachBatch(View a_view, ClaimedWater& a_claimed, std::vector<std::shared_ptr<const void>>& a_owners)
	{
		a_claimed = {};
		if (!FrameAnchors::IsRenderOwner())
			return;
		const std::uint32_t range = a_view == View::Mask ? 0u : 1u;
		if (void* run = Draws::TakeCpuRange(range, a_claimed.variant)) {
			a_claimed.cpuRun = run;
			return;
		}
		DCLF_ZONE("CS.DCLF.Water.TakeRange");
		std::shared_ptr<const void> owners;
		a_claimed.gpuRange = Draws::TakeGpuRange(range, a_claimed.variant, owners);
		if (a_claimed.gpuRange) {
			a_owners.push_back(std::move(owners));
			a_owners.push_back(a_claimed.gpuRange);
		}
	}
}
