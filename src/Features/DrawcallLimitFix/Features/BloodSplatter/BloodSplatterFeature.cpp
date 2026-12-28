// Blood splatter: the screen blood drawn by the render graph.

#include "Features/DrawcallLimitFix/Features/BloodSplatter/BloodSplatter.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <string>

namespace DCLF::Features::BloodSplatter
{
	namespace
	{
		void Install(Api::InstallContext&)
		{
			InstallHooks();
		}

		std::string Status()
		{
			return BloodSplatterDraws::Status();
		}
	}

	Api::Feature Feature()
	{
		return { .name = "blood splatter", .install = &Install, .preflight = &PreflightHooks, .status = &Status };
	}
}
