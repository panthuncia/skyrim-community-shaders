// The main pass's blended draw point, where the forward epoch runs.
// The blended draw is also where CS's deferred+water stage commits, every world frame, even when the forward epoch does not run.

#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/Extensions/Triggers.h"
#include "SceneRenderer/Render/IndirectDraws.h"

#include <cstdint>

namespace DCLF::Features::Forward
{
	namespace
	{
		Api::TriggerId blendedDraw;
	}

	void NativeBlendedDraw()
	{
		// The forward epoch draws the hosts after it.
		MenuViews::DrawWorldBlockOut();
		(void)FrameAnchors::TapPoint(::RenderGraph::Frame::SegmentId::Deferred);
		Extensions::TriggerScope trigger(blendedDraw);
		if (SubmitForwardEpoch())
			::RenderGraph::Frame::PostChain::NoteRefractionDrawn();
	}

	void BindTrigger(Api::InstallContext& a_context)
	{
		blendedDraw = a_context.FindTrigger("blended.draw");
	}
}
