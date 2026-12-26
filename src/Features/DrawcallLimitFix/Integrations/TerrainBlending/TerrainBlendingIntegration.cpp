// Terrain Blending: the classify input, its held groups, its mask (t55)
// and its near depth twin. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/TerrainBlending/TerrainBlending.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "ShaderCache.h"

#include "Features/TerrainBlending.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/FrameAnchors.h"

#include <cstdint>

namespace DCLF::Integrations::TerrainBlending
{
	namespace
	{
		using Flag = RE::BSShaderProperty::EShaderPropertyFlag;

		// Any thread. Whether Terrain Blending draws its terrain after the opaque pass in a frame DCLF draws.
		// Classification takes it once per pass and a change drops the verdicts.
		bool DefersTerrain()
		{
			// The adopted Enabled the frame follows, without the terrain virtual texture. With the texture on the terrain draws
			// opaque with the rest, and objects fade into it instead.
			return globals::features::terrainBlending.BlendsDepth();
		}

		// The mask (t55): the main depth the Z-prepass left, written by the blend, which commits read it after. Empty while it does not
		// hold the terrain, which no draw blends then.
		std::string_view MaskId()
		{
			return DefersTerrain() && ::TerrainBlendingPasses::Get().Holds() ? ::TerrainBlendingPasses::kMaskId : std::string_view{};
		}

		// Its terrain depth. The Z-prepass draws near terrain blocks into it.
		FrameAnchors::Texture TerrainDepthGraph()
		{
			return globals::features::terrainBlending.loaded ? ::TerrainBlendingPasses::Get().TerrainDepthGraph() : FrameAnchors::Texture();
		}

		// Its near test with its depth-pass eye, for the terrain group 1 twin buckets.
		bool NearTest(float (&a_eyeDistance)[4])
		{
			if (!DefersTerrain())
				return false;
			const auto& terrainEye = globals::features::terrainBlending.eyePosition;
			a_eyeDistance[0] = terrainEye.x;
			a_eyeDistance[1] = terrainEye.y;
			a_eyeDistance[2] = terrainEye.z;
			a_eyeDistance[3] = ::TerrainBlending::kTerrainDepthDistance;
			return true;
		}

		void Install(Api::InstallContext& a_context)
		{
			// Switching it moves the terrain and its no-blend meshes between their held groups and the native loop.
			const auto defers = a_context.RegisterClassifyInput({ .name = "terrain blending defers", .sample = &DefersTerrain });
			// While Terrain Blending holds the terrain, it draws in a group of its own: its near blocks' depth into the terrain depth and,
			// offset, into the main depth, and its colour blended after the opaque and decal draws, then the meshes that must not blend.
			// The terrain blocks use blend mode 1 with LESS_EQUAL and depth writes, and the no-blend meshes after them EQUAL, before the
			// blended decals. Each draw keeps its own alpha test and cull mode (its object row and key).
			// Blocks past the blend distance blend in the same group: no terrain depth lies under them, so the mask holds their own depth
			// and their alpha is 1.
			a_context.RegisterHeldGroup({ .heldWhile = defers, .slot = kTerrainRange, .name = "terrain", .order = 2,
				.propertyFlags = static_cast<std::uint64_t>(Flag::kMultiTextureLandscape) });
			a_context.RegisterHeldGroup({ .heldWhile = defers, .slot = kNoBlendRange, .name = "terrain-no-blend", .order = 3,
				.propertyFlags = static_cast<std::uint64_t>(Flag::kNoTransparencyMultiSample) });
			// Its mask, t55, each colour commit.
			a_context.RegisterFrameTexture({ .name = "terrain blending mask", .textureRegister = kMaskRegister, .graphResources = { ::TerrainBlendingPasses::kMaskId }, .graphId = &MaskId });
			// Its near blocks are drawn twice in the depth segment: into its terrain depth and, offset, into the main depth.
			a_context.RegisterNearTwin({ .name = "Terrain Blending's terrain depth",
				.resource = "cs.dclf.terrain-blending-depth",
				.nearTest = &NearTest,
				.graph = &TerrainDepthGraph });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "terrain blending", .install = &Install, .status = [] { return FeatureStatus(globals::features::terrainBlending); } };
	}
}
