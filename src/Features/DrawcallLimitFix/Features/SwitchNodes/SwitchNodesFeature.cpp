#include "Features/DrawcallLimitFix/Features/SwitchNodes/SwitchNodes.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::SwitchNodes
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterParent({ .parent = Api::EngineParent::Switch, .leaves = Api::ParentLeaves::SelectedLeaves });
		}
	}

	Api::Feature Feature()
	{
		return { "switch-nodes", &Install };
	}
}
