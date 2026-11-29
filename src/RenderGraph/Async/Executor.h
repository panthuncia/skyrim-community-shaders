#pragma once

#include <ORGModuleServices/Async/TbbScheduler.h>

namespace RenderGraph::Frame
{
	// CS's executor is OMS's oneTBB scheduler: the frame arena (frame-critical jobs, the Coordinator and Scene strands), the
	// normal arena (Preparation), the background arena (Background) and the blocking lane (Streaming). SharedExecutor
	// (Lanes.h) makes CS's one instance.
	using Executor = org::async::TbbScheduler;
}
