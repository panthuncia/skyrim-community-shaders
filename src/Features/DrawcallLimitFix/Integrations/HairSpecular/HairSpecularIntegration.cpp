#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/HairSpecular.h"

namespace DCLF::Integrations::HairSpecular
{
	namespace
	{
		std::string_view TangentShiftId() { return globals::features::hairSpecular.loaded ? ::HairSpecular::kTangentShiftId : std::string_view{}; }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "hair specular tangent shift", .textureRegister = 73, .graphResources = { ::HairSpecular::kTangentShiftId }, .graphId = &TangentShiftId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "hair specular", .install = &Install, .status = [] { return FeatureStatus(globals::features::hairSpecular); } };
	}
}
