// The main pass's blended draw point. CS's deferred+water stage commits here too, every world frame, even without the forward epoch.

#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"

#include "EnginePorts/ImageSpace/PostChain.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/Render/IndirectDraws.h"

#include <cstdint>

namespace DCLF::Features::Forward
{
	void NativeBlendedDraw()
	{
		// The forward epoch draws the hosts after it.
		MenuViews::DrawWorldBlockOut();
		(void)FrameAnchors::TapPoint(::RenderGraph::Frame::SegmentId::Deferred);
		if (SubmitForwardEpoch())
			::RenderGraph::Engine::PostChain::NoteRefractionDrawn();
	}
}
