#pragma once

#include "Buffer.h"
#include "ExtendedMaterials/LodTerrain.h"
#include "ExtendedMaterials/TerrainVT.h"
#include "ExtendedMaterials/TerrainVTBake.h"
#include "Snapshot/FrameSnapshot.h"

class TerrainPages;

struct ExtendedMaterials : Feature
{
	virtual inline std::string GetName() override { return "Extended Materials"; }
	virtual std::string GetDisplayName() override { return T("feature.extended_materials.name", "Extended Materials"); }
	virtual inline std::string GetShortName() override { return "ExtendedMaterials"; }
	virtual inline std::string_view GetShaderDefineName() override { return "EXTENDED_MATERIALS"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kMaterials; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.extended_materials.description", "Extended Materials adds advanced material effects including parallax occlusion mapping and complex material blending.\nThis feature enhances surface detail and depth perception for more realistic textures."),
			{ T("feature.extended_materials.key_feature_1", "Parallax occlusion mapping for depth"),
				T("feature.extended_materials.key_feature_2", "Complex material blending"),
				T("feature.extended_materials.key_feature_3", "Terrain heightmap support"),
				T("feature.extended_materials.key_feature_4", "Parallax shadows"),
				T("feature.extended_materials.key_feature_5", "Height-based texture blending") } };
	};

	/** @brief Returns true for Lighting and Grass shader types. */
	bool HasShaderDefine(RE::BSShader::Type shaderType) override;

	/** @brief Precompiles single-pass material projections on multilayer parallax meshes. */
	void GenerateShaderPermutations(RE::BSShader* shader) override;

	struct alignas(16) Settings
	{
		uint EnableComplexMaterial = 1;

		uint EnableParallax = 1;
		uint EnableTerrain = 0;
		uint EnableHeightBlending = 1;

		uint EnableShadows = 1;
		uint EnableParallaxWarpingFix = 1;

		uint EnableTerrainVT = 1;  // read once, at SetupResources
		uint pad{};
	};
	STATIC_ASSERT_ALIGNAS_16(Settings);

	Settings settings;

	/** @brief Enables bLandSpecular INI setting when terrain parallax is active. */
	virtual void DataLoaded() override;

	/** @brief Draws the ImGui settings UI for complex material, parallax, and shadow options. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;

	/** @brief Registers the snapshot block. */
	virtual void PostPostLoad() override;

	/** @brief Makes the terrain virtual texture and the LOD terrain, when the setting asks for them. */
	virtual void SetupResources() override;

	/** @brief Hands the terrain pages' lane this frame's view and land, and drops shader variants when TerrainVTActive() changed. */
	virtual void EarlyPrepass() override;

	/** @brief Reads the LOD terrain again and rebakes its pages when Seasons of Skyrim is loaded: a save can hold another season in the same worldspace. */
	virtual void GameLoaded() override;
	/** @brief The terrain pages read the land again: the new forms may be another load order's. */
	virtual void FormsReloaded() override;

	/** @brief Bakes every page of the terrain virtual texture again. */
	virtual void ClearShaderCache() override;

	/**
	 * @brief Defines EM_TERRAIN_VT while TerrainVTActive(); without it landscape shaders blend their layers directly.
	 */
	virtual std::vector<std::pair<std::string_view, std::string_view>> GetShaderDefineOptions() override;

	/**
	 * @brief True while the terrain virtual texture exists and Drawcall Limit Fix draws the land on the GPU. Terrain Blending, when
	 * loaded and enabled, only decides whether objects also fade into the ground through the RVT.
	 */
	bool TerrainVTActive() const;

	/** @brief Extended Materials' snapshot block: what the terrain virtual texture reads of the game, captured on the game thread. */
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::ExtendedMaterials;

		RE::FormID landWorldSpace = 0;                     // LandWorldSpace()
		std::vector<LandCell> landCells;                   // TerrainVTBake::LandCells()
		std::shared_ptr<const LandscapeSeamsDrawn> seams;  // LandscapeSeamsFix::GetDrawn(), as of the update before
		bool operator==(const Block&) const = default;
	};

	/** @brief Fills the block while the terrain virtual texture runs. Registered with Snapshot::RegisterCapture in PostPostLoad. Game thread. */
	static void Capture(Snapshot::Builder& a_builder);

	/** @brief The worldspace whose LAND the player's exterior cell uses (parents that share land data), or 0 indoors. Game state. */
	static RE::FormID LandWorldSpace();

	/** @brief What a page holds depends on these: a change evicts every page. */
	uint64_t TerrainVTContentKey() const;

	/// Settings::EnableTerrainVT at SetupResources. The texture is made then or not at all.
	bool terrainVTAtBoot = false;

	LodTerrain lodTerrain;
	/// TerrainVTActive() at the last EarlyPrepass; unset before the first.
	std::optional<bool> terrainVTWasActive;

	TerrainVT terrainVT;

	TerrainVTBake terrainVTBake;

	/// Made at SetupResources with the terrain virtual texture, null without it: owns the three above on its lane, and hands the render thread each frame's pages.
	std::shared_ptr<TerrainPages> terrainPages;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	virtual bool IsCore() const override { return true; };
};
