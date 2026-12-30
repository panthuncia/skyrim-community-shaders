#include "Features/DrawcallLimitFix/Features/Skins/Skins.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::Skins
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
		return { "skins", &Install };
	}
}
