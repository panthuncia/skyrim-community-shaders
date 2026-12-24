#pragma once

#include <cstdint>

#include "Buffer.h"
#include "Snapshot/FrameSnapshot.h"
#include "Utils/Setting.h"

struct ScreenSpaceShadows : Feature
{
public:
	/** @brief Binds the shape settings to their frame variables. The global is the only instance. */
	ScreenSpaceShadows();

	virtual inline std::string GetName() override { return "Screen Space Shadows"; }
	virtual std::string GetDisplayName() override { return T("feature.screen_space_shadows.name", "Screen Space Shadows"); }
	virtual inline std::string GetShortName() override { return "ScreenSpaceShadows"; }
	virtual inline std::string_view GetShaderDefineName() override { return "SCREEN_SPACE_SHADOWS"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	/** @brief Returns a localized description and list of key features for the UI summary panel. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.screen_space_shadows.description", "Screen Space Shadows enhances shadow quality by adding detailed contact shadows and improving shadow accuracy.\nThis technique adds fine-detail shadows that traditional shadow mapping might miss."),
			{ T("feature.screen_space_shadows.key_feature_1", "Enhanced contact shadows"),
				T("feature.screen_space_shadows.key_feature_2", "Improved shadow detail"),
				T("feature.screen_space_shadows.key_feature_3", "Better shadow accuracy"),
				T("feature.screen_space_shadows.key_feature_4", "Fine-scale shadow effects"),
				T("feature.screen_space_shadows.key_feature_5", "Configurable shadow contrast") } };
	}

	bool HasShaderDefine(RE::BSShader::Type shaderType) override;

	/** @brief The settings block RaymarchCS reads, in RaymarchCB. Its layout is fixed. */
	struct GpuBendSettings
	{
		float SurfaceThickness = 0.02f;
		float BilinearThreshold = 0.02f;
		float ShadowContrast = 1.0f;
		uint Enable = 1;
		uint SampleCount = 1;
		uint pad0[3]{};
	};
	static_assert(sizeof(GpuBendSettings) == 32);

	/** @brief The CPU settings. Enable sets the raymarch pass, SampleCount the program. */
	struct BendSettings
	{
		float SurfaceThickness = 0.02f;
		float BilinearThreshold = 0.02f;
		float ShadowContrast = 1.0f;
		CS::Setting<std::uint32_t> Enable = 1;
		CS::Setting<std::uint32_t> SampleCount = 1;
	};

	BendSettings bendSettings;

	/** @brief The GPU block from the settings. */
	GpuBendSettings GetGpuSettings() const;

	/** @brief Contact shadows for clustered local lights (the sun stays on Bend), kept short and traced without accumulation over frames. */
	struct LocalContactSettings
	{
		CS::Setting<bool> LocalContactEnable = true;  ///< On by default.
		CS::Setting<float> LocalContactStrength = 1.0f;
	};

	LocalContactSettings localContact;

	static constexpr uint32_t MAX_CONTACT_LIGHTS = 64;      ///< Mirrored in LocalContactCS.hlsl; one thread per light in its 8x8 groups.
	static constexpr float CONTACT_MAX_DISTANCE = 1024.0f;  ///< Mirrors MAX_DISTANCE in LocalContactCS.hlsl.

	struct alignas(16) LocalContactCB
	{
		float FullSize[2];
		float OutputSize[2];
		float Strength;
		uint32_t LightCount;
		uint32_t pad[2];
		struct alignas(16) Light
		{
			float3 Position;
			float InvRange;
			float Intensity;
			float Strength;
			float Reach;
			float pad;
		} Lights[MAX_CONTACT_LIGHTS];
	};
	STATIC_ASSERT_ALIGNAS_16(LocalContactCB);

	/** @brief Fills the light list with the nearest lights in view. */
	void GatherContactLights(LocalContactCB& a_data);

	struct alignas(16) RaymarchCB
	{
		// Runtime data returned from BuildDispatchList():
		float LightCoordinate[4];  // Values stored in DispatchList::LightCoordinate_Shader by BuildDispatchList()
		int WaveOffset[2];         // Values stored in DispatchData::WaveOffset_Shader by BuildDispatchList()

		// Renderer Specific Values:
		float FarDepthValue;   // Set to the Depth Buffer Value for the far clip plane, as determined by renderer projection matrix setup (typically 0).
		float NearDepthValue;  // Set to the Depth Buffer Value for the near clip plane, as determined by renderer projection matrix setup (typically 1).

		// Sampling data:
		float InvDepthTextureSize[2];  // Inverse of the texture dimensions for 'DepthTexture' (used to convert from pixel coordinates to UVs)
									   // If 'PointBorderSampler' is an Unnormalized sampler, then this value can be hard-coded to 1.
									   // The 'USE_HALF_PIXEL_OFFSET' macro might need to be defined if sampling at exact pixel coordinates isn't precise (e.g., if odd patterns appear in the shadow).

		float2 DynamicRes;

		GpuBendSettings settings;
	};
	STATIC_ASSERT_ALIGNAS_16(RaymarchCB);

	/** @brief Sets up both graph clients. */
	virtual void SetupResources() override;

	/** @brief Draws the ImGui settings UI for screen-space shadow configuration. */
	virtual void DrawSettings() override;

	/** @brief The quantized sample count for a_multiplier (the setting, clamped to 1-4) at a_renderSize. */
	static uint ScaleSampleCount(uint a_multiplier, float2 a_renderSize);

	/** @brief Bend's dispatch list for this frame: each dispatch's constants and thread-group counts. */
	struct Dispatches
	{
		static constexpr uint32_t kMax = 8;  // Bend::DispatchList's capacity
		RaymarchCB constants[kMax]{};
		uint32_t groups[kMax][3]{};
		uint32_t count = 0;
	};

	/**
	* @brief Whether a shader reads the sun's or moon's contact shadows, in the adopted snapshot: under a full sky, outside interior
	* cells. An interior cell that shows its sky has a full one too, but there every reader skips them (SharedData::InInterior). A
	* worldspace without a sky keeps them, for its distant trees (DistantTree.hlsl).
	*/
	static bool SunShadowsRead();

	/**
	 * @brief This frame's raymarch dispatches, from the sun's direction and the render size (Util::RenderSize).
	 */
	Dispatches BuildDispatches() const;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
};
