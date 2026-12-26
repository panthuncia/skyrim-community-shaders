// Atmosphere and Fog: its medium's atlases and parameters (t104, t107, t108) as frame textures. Callbacks read the feature live.
// The reflection faces read the reflection medium there instead (per-epoch views).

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
		// The published medium's ids, so the commits read the graph resources, ordered after the Prepass anchor.
		template <const std::string_view& Id>
		std::string_view MediumId()
		{
			return ViewAtmospherePasses::Get().MediumPublished() ? Id : std::string_view{};
		}

		// The faces' epochs read the reflection medium's ids, published at setup (ViewAtmosphereReflection). Its parameters say
		// no medium on runs it does not run. Without it the faces read the null texture.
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
