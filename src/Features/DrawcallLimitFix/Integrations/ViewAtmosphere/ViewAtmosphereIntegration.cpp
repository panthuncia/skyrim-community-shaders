// Atmosphere and Fog's medium (Common/ViewAtmosphere.hlsli) as frame textures. DCLF's own buffers have the registers that the header
// gives the medium by default, t125-t127, so its draws read it elsewhere.

#include "Features/DrawcallLimitFix/Integrations/ViewAtmosphere/ViewAtmosphere.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/ViewAtmosphere.h"
#include "Features/ViewAtmosphere/ViewAtmospherePasses.h"
#include "Features/ViewAtmosphere/ViewAtmosphereReflection.h"

#include <Render/Runtime/NullViews.h>

namespace DCLF::Integrations::ViewAtmosphere
{
	namespace
	{
		template <const std::string_view& Id>
		std::string_view MediumId()
		{
			return ViewAtmospherePasses::Get().MediumPublished() ? Id : std::string_view{};
		}

		// The reflection medium is published at setup, and its parameters say no medium in the runs it is not made in.
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog luminance", .textureRegister = kLuminanceRegister, .faces = true, .graphResources = { ViewAtmospherePasses::kLuminanceId }, .facesGraphResources = { ViewAtmosphereReflection::kLuminanceId }, .graphId = &MediumId<ViewAtmospherePasses::kLuminanceId>, .declared = org::runtime::NullViewKind::Texture3D });
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog transmittance", .textureRegister = kTransmittanceRegister, .faces = true, .graphResources = { ViewAtmospherePasses::kTransmittanceId }, .facesGraphResources = { ViewAtmosphereReflection::kTransmittanceId }, .graphId = &MediumId<ViewAtmospherePasses::kTransmittanceId>, .declared = org::runtime::NullViewKind::Texture3D });
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog parameters", .textureRegister = kParametersRegister, .faces = true, .graphResources = { ViewAtmospherePasses::kParametersId }, .facesGraphResources = { ViewAtmosphereReflection::kParametersId }, .graphId = &MediumId<ViewAtmospherePasses::kParametersId>, .declared = org::runtime::NullViewKind::StructuredBuffer });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "atmosphere and fog", .install = &Install, .status = [] { return FeatureStatus(globals::features::viewAtmosphere); } };
	}
}
