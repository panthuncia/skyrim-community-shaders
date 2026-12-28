// Registers the billboards feature: the billboard parent.

#include "Features/DrawcallLimitFix/Features/Billboards/Billboards.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Settings/Switches.h"

namespace DCLF::Features::Billboards
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterParent({ .parent = Api::EngineParent::Billboard, .leaves = Api::ParentLeaves::TurnedShapes });
			// NiBillboardNode's pass (AE 71061) runs each child's UpdateDownwardPass before ParticleSnapshots takes its snapshot.
			a_context.RegisterParent({ .parent = Api::EngineParent::Billboard, .leaves = Api::ParentLeaves::ParticleSystems });
		}
	}

	Api::Feature Feature()
	{
		return { "billboards", &Install };
	}
}
