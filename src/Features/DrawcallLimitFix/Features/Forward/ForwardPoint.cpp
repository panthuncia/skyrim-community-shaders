// The main pass's blended draw point, where the forward epoch runs.
// The blended draw is also where CS's deferred+water stage (and the water and post-water stages that DCLF's water epochs split
// off it) commits, every world frame, even when the forward epoch does not run.

#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"

#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/Extensions/Triggers.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "Globals.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>
#include <utility>

namespace DCLF::Features::Forward
{
	namespace
	{
		Api::TriggerId blendedDraw;
	}

	void NativeBlendedDraw(bool a_afterWater)
	{
		// Under water, the water comes after this point, so the sun stage's water steps draw it.
		if (!a_afterWater) {
			static bool logged = false;
			if (!std::exchange(logged, true))
				logger::info("[DCLF] forward: the main pass's blended draw came before the water (the camera is under water)");
		}
		// The forward epoch draws the hosts after it.
		MenuViews::DrawWorldBlockOut();
		// The stages before the blended draw end here, in frame order: DCLF's water epochs may have split deferred+water.
		for (const auto stage : { ::RenderGraph::Frame::SegmentId::Deferred, ::RenderGraph::Frame::SegmentId::Water, ::RenderGraph::Frame::SegmentId::PostWater })
			(void)FrameAnchors::TapPoint(stage);
		Extensions::TriggerScope trigger(blendedDraw);
		if (SubmitForwardEpoch())
			Family::MarkRefractionNormals();
	}

	void BindTrigger(Api::InstallContext& a_context)
	{
		blendedDraw = a_context.FindTrigger("blended.draw");
	}
}
