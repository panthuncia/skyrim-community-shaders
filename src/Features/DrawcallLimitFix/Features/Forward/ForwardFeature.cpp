
#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::Forward
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			// Blended Lighting geometry.
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::Forward });
			// Refraction geometry's only main pass is a Utility RENDER_NORMAL pass into kREFRACTION_NORMALS.
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::Refraction });
			BindTrigger(a_context);
			RegisterReport(a_context);
		}
	}

	Api::Feature Feature()
	{
		return { .name = "forward", .install = &Install };
	}
}
