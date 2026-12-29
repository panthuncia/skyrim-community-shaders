
#include "Features/DrawcallLimitFix/Features/TextureTransforms/TextureTransforms.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Features::TextureTransforms
{
	namespace
	{
		void Install(Api::InstallContext& a_context)
		{
			RegisterPool(a_context);
			RegisterPass(a_context);
			RegisterProduct(a_context);
			// So a capture or controller write that moved only these leaves the records as they are.
			a_context.RegisterFrameVSVariablePatch();
		}
	}

	Api::Feature Feature()
	{
		return { "texture-transforms", &Install };
	}
}
