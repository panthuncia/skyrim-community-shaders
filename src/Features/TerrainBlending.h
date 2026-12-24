#pragma once

#include "Utils/Setting.h"

#include <cstdint>

/** @brief Provides seamless depth-based blending between terrain and objects to eliminate harsh transitions. */
struct TerrainBlending : Feature
{
private:
	static constexpr std::string_view MOD_ID = "157076";

public:
	/** @brief Binds Enabled to its frame variable. The global is the only instance. */
	TerrainBlending();

	virtual inline std::string GetName() override { return "Terrain Blending"; }
	virtual std::string GetDisplayName() override { return T("feature.terrain_blending.name", "Terrain Blending"); }
	/** @brief Returns the short identifier name. */
	virtual inline std::string GetShortName() override { return "TerrainBlending"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "TERRAIN_BLENDING"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLandscapeAndTextures; }
	/** @brief Returns a description and list of key features for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.terrain_blending.description", "Provides seamless blending between terrain and objects, eliminating harsh transitions where objects meet the ground for more natural-looking landscapes."),
			{ T("feature.terrain_blending.key_feature_1", "Seamless terrain-to-object blending transitions"),
				T("feature.terrain_blending.key_feature_2", "Advanced depth buffer manipulation for smooth integration"),
				T("feature.terrain_blending.key_feature_3", "Support for alternative terrain rendering modes"),
				T("feature.terrain_blending.key_feature_4", "Multi-pass rendering optimization for complex scenes"),
				T("feature.terrain_blending.key_feature_5", "Enhanced visual continuity in landscape interactions") } };
	};

	virtual inline bool HasShaderDefine(RE::BSShader::Type) override { return true; }

	/** @brief The settings block the shaders read (the FeatureData copy). Its layout is fixed. */
	struct GpuSettings
	{
		uint32_t Enabled = 1;
		uint32_t pad[3]{};
	};
	STATIC_ASSERT_ALIGNAS_16(GpuSettings);

	/** @brief The CPU settings. Enabled changes the frame's shape (the blend's client, the depth readers' source). */
	struct Settings
	{
		CS::Setting<std::uint32_t> Enabled = 1;
	};

	Settings settings;

	/** @brief The GPU block, with the Enabled the frame follows. */
	GpuSettings GetCommonBufferData() const;

	/**
	 * @brief Whether this frame blends: the adopted Enabled, so the blend's client, the depth table, the GPU block and every reader
	 * switch in one frame. Without frame revisions, the setting itself. Any thread (DCLF's classification reads it too).
	 */
	bool FrameEnabled() const;

	/** @brief Draws the ImGui settings panel for Terrain Blending configuration. */
	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	/** @brief Makes the graph's terrain and blended depths, and keeps the engine's depth views. */
	virtual void SetupResources() override;

	/** @brief What the feature decided and from what, for a diagnostic capture. Render thread. */
	std::string DescribeState() const;
	/** @brief Registers the diagnostic capture's state. */
	virtual void PostPostLoad() override;
	/** @brief Disables the vanilla land fade INI setting after game data is loaded. */
	virtual void DataLoaded() override;

	/**
	 * True while Extended Materials' terrain virtual texture is active (TerrainVTActive): terrain draws opaque, with no terrain
	 * depth pass. With the toggle on, objects fade into the ground through the RVT instead of terrain fading over
	 * them by depth. Decided once a frame, at the depth prepass.
	 */
	bool useTerrainVT = false;

	/** @brief True when terrain fades over objects by depth (the frame's adopted Enabled), so the blended depth textures are current. */
	bool BlendsDepth() const { return loaded && FrameEnabled() && !useTerrainVT; }

	RE::NiPoint3 eyePosition;

	/**
	 * Distance from the eye within which terrain gets a separate depth pass and can blend over objects: a terrain block whose bound
	 * comes within this of the eye is drawn into the terrain depth and offset into the main depth. Drawcall Limit Fix's GPU test is
	 * the same (kTerrainDepthDistance).
	 */
	static constexpr float kBlendDistance = 1024.0f;
	/** @brief kBlendDistance, under the name Drawcall Limit Fix's terrain classification reads. */
	static constexpr float kTerrainDepthDistance = kBlendDistance;

	/**
	 * @brief Runs the main depth pass with Terrain Blending's work around it: the blended depth named in the depth table, then the
	 * blend (the DepthDone anchor). Native's RenderDepth calls it with its own depth pass. Render thread.
	 */
	void AroundDepthPass(void (*a_render)(bool, bool), bool a1, bool a2);

	/**
	 * @brief The view of the graph's blended depth (a_16bit: the R16 one) that the depth table and D3D11 readers get. Null while the
	 * graph does not hold a blend.
	 */
	ID3D11ShaderResourceView* GetBlendedDepthSRV(bool a_16bit = false) const;

	/** @brief The depth table's own views, saved while it names the blended depth. */
	ID3D11ShaderResourceView* depthSRVBackup = nullptr;
	ID3D11ShaderResourceView* prepassSRVBackup = nullptr;

	/**
	 * @brief Points the depth table back at the engine's own views, after the opaque pass: the final depth is copied into the prepass
	 * copy, and everything later (water included) reads that instead of the blended prepass depth. Render thread.
	 */
	void RestoreDepthTable();
};
