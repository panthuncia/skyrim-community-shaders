// DCLF draws the leaves under an NiSwitchNode, such as trees' and harvestables', on frames when every switch on their path selects their
// branch (dclf-architecture.md, "Switch nodes"). Core keeps the selections, since the entry ownership follows every switch below a root.

#include "Features/DrawcallLimitFix/Features/FeatureList.h"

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
