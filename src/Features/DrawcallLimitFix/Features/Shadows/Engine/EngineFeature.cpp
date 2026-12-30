#include "Features/DrawcallLimitFix/Features/Shadows/Engine/Engine.h"

namespace DCLF::Features::Shadows::Engine
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			RegisterPasses(a_context);
			InstallCasterHooks();
		}
	}

	Api::Feature Feature()
	{
		return { .name = "shadow-epochs", .install = &Install, .preflight = &PreflightCasterHooks };
	}
}
