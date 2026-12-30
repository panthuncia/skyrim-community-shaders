#include "Engine.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/Lifetime.h"
#include "SceneRenderer/Observe/ReleaseGuard.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/LightingConstants.h"

namespace DCLF::Reports
{
	std::string ReleaseGuardLine()
	{
		if (!ReleaseGuard::Installed())
			return {};
		const auto c = ReleaseGuard::Take();
		return fmt::format(
			"[DCLF] release guard (CS_DCLF_RELEASE_GUARD): engine objects' last releases on DCLF's threads: scene lane {}, executor/pool {} "
			"({} without a class name){}{}{}{}",
			c.lane, c.pool, c.unnamed, c.lane || c.pool ? " <- LANE ENGINE RELEASE; first: " : " <- OK", c.first ? c.first : "", c.lane || c.pool ? ", last: " : "",
			(c.lane || c.pool) && c.last ? c.last : "");
	}

	std::string LifetimeLine()
	{
		const auto c = Engine::Lifetime::TakeCounts();
		if (!c.offChainFadeNodes && !c.unreadableSkins)
			return {};
		return fmt::format(
			"[DCLF] engine lifetimes (Engine::Lifetime): fade nodes refused off their geometry's chain {}; skins refused, not under their actor's 3D {}",
			c.offChainFadeNodes, c.unreadableSkins);
	}
}
