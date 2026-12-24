// Hair Specular: its tangent shift texture (t73), a frame texture. The render thread's callback reads the feature live.

#include "Features/DrawcallLimitFix/Integrations/HairSpecular/HairSpecular.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/HairSpecular.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::HairSpecular
{
	namespace
	{
		std::string_view TangentShiftId() { return globals::features::hairSpecular.loaded ? ::HairSpecular::kTangentShiftId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			// No view: the reflection's faces read null.
			a_context.RegisterFrameTexture({ .name = "hair specular tangent shift", .textureRegister = kTangentShiftRegister,
				.graphResources = { ::HairSpecular::kTangentShiftId }, .graphId = &TangentShiftId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "hair specular", .install = &Install, .status = [] { return FeatureStatus(globals::features::hairSpecular); } };
	}
}
