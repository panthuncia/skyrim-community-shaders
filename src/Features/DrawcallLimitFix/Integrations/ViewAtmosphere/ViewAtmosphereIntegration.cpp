// Atmosphere and Fog: its medium's atlases and parameters (t104, t107, t108) as frame textures. Callbacks read the feature live.
// The reflection faces read the reflection medium there instead (per-epoch views).

#include "Features/DrawcallLimitFix/Integrations/ViewAtmosphere/ViewAtmosphere.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/ViewAtmosphere.h"
#include "Features/ViewAtmosphere/ViewAtmospherePasses.h"
#include "Features/ViewAtmosphere/ViewAtmosphereReflection.h"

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

		// Until the medium is published the commits read the null texture.
		void* NoView() { return nullptr; }

		// The faces' epochs read the reflection medium's ids, published at setup (ViewAtmosphereReflection). Its parameters say
		// no medium on runs it does not run. Without it the faces read the null texture.
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog luminance", .textureRegister = kLuminanceRegister, .view = &NoView, .graphResources = { ViewAtmospherePasses::kLuminanceId }, .facesGraphResources = { ViewAtmosphereReflection::kLuminanceId }, .graphId = &MediumId<ViewAtmospherePasses::kLuminanceId> });
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog transmittance", .textureRegister = kTransmittanceRegister, .view = &NoView, .graphResources = { ViewAtmospherePasses::kTransmittanceId }, .facesGraphResources = { ViewAtmosphereReflection::kTransmittanceId }, .graphId = &MediumId<ViewAtmospherePasses::kTransmittanceId> });
			a_context.RegisterFrameTexture({ .name = "atmosphere and fog parameters", .textureRegister = kParametersRegister, .view = &NoView, .graphResources = { ViewAtmospherePasses::kParametersId }, .facesGraphResources = { ViewAtmosphereReflection::kParametersId }, .graphId = &MediumId<ViewAtmospherePasses::kParametersId> });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "atmosphere and fog", .install = &Install, .status = [] { return FeatureStatus(globals::features::viewAtmosphere); } };
	}
}
