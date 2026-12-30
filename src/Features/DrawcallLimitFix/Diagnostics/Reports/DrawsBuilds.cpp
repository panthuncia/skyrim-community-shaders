#include "Draws.h"

#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Reports
{
	void ColourSunTestLine(std::uint32_t a_empty, std::uint32_t a_frames)
	{
		logger::info("[DCLF] colour sun test: {} of {} frames without the sun's cascades{}", a_empty, a_frames, a_empty ? " <- NO CASCADES" : " <- OK");
	}
}
