#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"

namespace DCLF::Integrations::TerrainShadows
{
	namespace
	{
		// The faces' commit follows the shadow maps, so the map is this frame's there too.
		std::string_view ShadowHeightId()
		{
			const auto& terrainShadows = globals::features::terrainShadows;
			return terrainShadows.loaded && terrainShadows.settings.EnableTerrainShadow.Adopted() && TerrainShadowsPasses::Get().HasHeightmap() ?
			           TerrainShadowsPasses::kShadowHeightId :
			           std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "terrain shadows height", .textureRegister = 60, .faces = true, .graphResources = { TerrainShadowsPasses::kShadowHeightId }, .graphId = &ShadowHeightId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "terrain shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::terrainShadows); } };
	}
}
