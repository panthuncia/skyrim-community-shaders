// Terrain Shadows: its shadow height map (t60), a frame texture. The render thread's callback reads the feature live.

#include "Features/DrawcallLimitFix/Integrations/TerrainShadows/TerrainShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/ORGTerrainShadows.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::TerrainShadows
{
	namespace
	{
		// The view EarlyPrepass binds at t60 while terrain shadows are on. It is already this frame's at the faces' commit, which follows the shadow maps.
		// Null while they are off, which the shaders test, or before the map exists.
		void* ShadowHeightView()
		{
			const auto& terrainShadows = globals::features::terrainShadows;
			return terrainShadows.loaded && terrainShadows.settings.EnableTerrainShadow ? terrainShadows.GetShadowHeightSRV() : nullptr;
		}

		// On the ORG path the view is the graph texture's export, so commits read it ordered after the update at the EarlyPrepass anchor.
		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "terrain shadows height", .textureRegister = kShadowHeightRegister, .view = &ShadowHeightView,
				.graphResources = { ORGTerrainShadows::kShadowHeightId } });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "terrain shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::terrainShadows); } };
	}
}
