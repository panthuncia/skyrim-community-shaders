#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::Forward
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			RegisterReport(a_context);
		}
	}

	Api::Feature Feature()
	{
		return { .name = "forward", .install = &Install };
	}
}
