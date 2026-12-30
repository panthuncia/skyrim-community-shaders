// The main pass's blended draw point. CS's deferred+water stage commits here too, every world frame, even without the forward epoch.

#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"

#include "EnginePorts/ImageSpace/PostChain.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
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
			::RenderGraph::Engine::PostChain::NoteRefractionDrawn();
	}

	void BindTrigger(Api::InstallContext& a_context)
	{
		blendedDraw = a_context.FindTrigger("blended.draw");
	}
}
