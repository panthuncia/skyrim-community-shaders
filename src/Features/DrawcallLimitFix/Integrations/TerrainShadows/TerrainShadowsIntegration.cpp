// Terrain Shadows: its shadow height map (t60), a frame texture. The render thread's callback reads the feature live.

#include "Features/DrawcallLimitFix/Integrations/TerrainShadows/TerrainShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"

namespace DCLF::Integrations::TerrainShadows
{
	namespace
	{
		void* NoView() { return nullptr; }

		// The map while terrain shadows are on. It is already this frame's at the faces' commit, which follows the shadow maps. None while
		// they are off, which the shaders test, or before the first heightmap.
		std::string_view ShadowHeightId()
		{
			const auto& terrainShadows = globals::features::terrainShadows;
			return terrainShadows.loaded && terrainShadows.settings.EnableTerrainShadow && TerrainShadowsPasses::Get().HasHeightmap() ?
			           TerrainShadowsPasses::kShadowHeightId :
			           std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "terrain shadows height", .textureRegister = kShadowHeightRegister, .view = &NoView, .graphResources = { TerrainShadowsPasses::kShadowHeightId }, .graphId = &ShadowHeightId });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "terrain shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::terrainShadows); } };
	}
}
