#pragma once

#include "Buffer.h"
#include "Features/LightLimitFix.h"
#include "Snapshot/FrameSnapshot.h"
#include "Utils/Setting.h"

struct ExponentialHeightFog : Feature
{
private:
	static constexpr std::string_view MOD_ID = "180146";

public:
	/** @brief Binds the shape settings to their frame variables. The global is the only instance. */
	ExponentialHeightFog();

	virtual inline std::string GetName() override { return "Exponential Height Fog"; }
	virtual std::string GetDisplayName() override { return T("feature.exponential_height_fog.name", "Exponential Height Fog"); }
	virtual inline std::string GetShortName() override { return "ExponentialHeightFog"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSky; }

	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.exponential_height_fog.description", "Exponential Height Fog adds a realistic fog effect that increases in density with height, enhancing atmospheric depth and immersion in the game environment."),
			{ T("feature.exponential_height_fog.key_feature_1", "Added exponential height fog effect"),
				T("feature.exponential_height_fog.key_feature_2", "Adapted to vanilla fog settings"),
				T("feature.exponential_height_fog.key_feature_3", "Creates atmospheric depth") } };
	};

	virtual inline std::string_view GetShaderDefineName() override { return "EXP_HEIGHT_FOG"; }
	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	/** @brief Draws the ImGui settings UI for fog parameters and volumetric fog options. */
	virtual void DrawSettings() override;
	/** @brief Sets up the volumetric fog on the render graph. */
	virtual void SetupResources() override;
	/** @brief Stages the volumetric fog's frame (ExponentialHeightFogPasses::Prepass). */
	virtual void Prepass() override;

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	/** @brief The settings block the shaders read (the FeatureData copy). Its layout is fixed. */
	struct alignas(16) GpuSettings
	{
		uint enabled = 0;
		uint useDynamicCubemaps = 1;
		float startDistance = 0.0f;
		float fogHeight = 0.0f;
		float fogHeightFalloff = 0.2f;
		float fogDensity = 0.005f;
		float fogHeight2 = 0.0f;
		float fogHeightFalloff2 = 0.2f;
		float fogDensity2 = 0.0f;
		float directionalInscatteringMultiplier = 1.0f;
		float directionalInscatteringAnisotropy = 0.2f;
		uint useSkyIBL = 1;
		float4 inscatteringTint = { 1.0f, 1.0f, 1.0f, 1.0f };
		float cubemapMipLevel = 8.0f;
		float sunlightAttenuationAmount = 1.0f;
		uint respectVanillaFogFade = 0;
		uint disableVanillaFog = 1;
		float4 fogInscatteringColor = { 0.0f, 0.0f, 0.0f, 1.0f };
		float originalFogColorAmount = 0.0f;
		uint volumetricFogEnabled = 0;
		float volumetricFogStartDistance = 0.0f;
		float volumetricFogNearFadeInDistance = 1000.0f;
		float4 volumetricFogAlbedo = { 1.0f, 1.0f, 1.0f, 1.0f };
		float4 volumetricFogEmissive = { 0.0f, 0.0f, 0.0f, 0.0f };
		float volumetricDirectionalScatteringIntensity = 1.0f;
		float volumetricSkyLightingIntensity = 1.0f;
		float volumetricFogScatteringDistribution = 0.2f;
		float volumetricFogExtinctionScale = 1.0f;
		float volumetricLocalLightScatteringIntensity = 1.0f;
		float volumetricFogNoiseScale = 0.0f;  // noise frequency per unit; 0 = disabled
		float volumetricFogNoiseThreshold = 0.5f;
		float pad3 = 0.0f;
		float3 volumetricFogNoiseVelocity = { 0.0f, 0.0f, 0.0f };
		float pad0 = 0.0f;
		float4 originalFogColorOverride = { 1.0f, 1.0f, 1.0f, 0.0f };  // rgb = replaces the weather fog colour, a = blend amount
	};
	STATIC_ASSERT_ALIGNAS_16(GpuSettings);
	static_assert(sizeof(GpuSettings) == 208);

	/** @brief The CPU settings. The ones that change the frame's shape are CS::Setting. */
	struct Settings
	{
		CS::Setting<std::uint32_t> enabled = 0;
		CS::Setting<std::uint32_t> useDynamicCubemaps = 1;
		float startDistance = 0.0f;
		float fogHeight = 0.0f;
		float fogHeightFalloff = 0.2f;
		CS::Setting<float> fogDensity = 0.005f;
		float fogHeight2 = 0.0f;
		float fogHeightFalloff2 = 0.2f;
		CS::Setting<float> fogDensity2 = 0.0f;
		float directionalInscatteringMultiplier = 1.0f;
		float directionalInscatteringAnisotropy = 0.2f;
		CS::Setting<std::uint32_t> useSkyIBL = 1;
		float4 inscatteringTint = { 1.0f, 1.0f, 1.0f, 1.0f };
		float cubemapMipLevel = 8.0f;
		float sunlightAttenuationAmount = 1.0f;
		uint respectVanillaFogFade = 0;
		uint disableVanillaFog = 1;
		float4 fogInscatteringColor = { 0.0f, 0.0f, 0.0f, 1.0f };
		float originalFogColorAmount = 0.0f;
		CS::Setting<std::uint32_t> volumetricFogEnabled = 0;
		float volumetricFogStartDistance = 0.0f;
		float volumetricFogNearFadeInDistance = 1000.0f;
		float4 volumetricFogAlbedo = { 1.0f, 1.0f, 1.0f, 1.0f };
		float4 volumetricFogEmissive = { 0.0f, 0.0f, 0.0f, 0.0f };
		float volumetricDirectionalScatteringIntensity = 1.0f;
		float volumetricSkyLightingIntensity = 1.0f;
		float volumetricFogScatteringDistribution = 0.2f;
		CS::Setting<float> volumetricFogExtinctionScale = 1.0f;
		float volumetricLocalLightScatteringIntensity = 1.0f;
		float volumetricFogNoiseScale = 0.0f;  // noise frequency per unit; 0 = disabled
		float volumetricFogNoiseThreshold = 0.5f;
		float3 volumetricFogNoiseVelocity = { 0.0f, 0.0f, 0.0f };
		float4 originalFogColorOverride = { 1.0f, 1.0f, 1.0f, 0.0f };  // rgb = replaces the weather fog colour, a = blend amount
	} settings;

	/**
	 * @brief Skip drawing height fog while the world map is open.
	 * Drawing only: the volumetric prepass keeps accumulating its temporal history, so the fog is
	 * already converged when the map closes. CPU-side, so it is not part of the shader-visible Settings.
	 */
	static constexpr bool kDefaultDisableInWorldMap = true;  // Weather fog over map-camera distances hides the map.
	bool disableInWorldMap = kDefaultDisableInWorldMap;

	/** @brief The GPU block built from the settings, with the colours in the working space. */
	GpuSettings GetCommonBufferData() const;
	/** @brief Reports whether height fog contributes in the current scene. */
	bool IsActive() const { return loaded && settings.enabled && !IsSuppressed() && !IsHiddenInWorldMap(); }

	/** @brief The inputs a volumetric fog pass may sample: the bits of a grid's flags. The VolumetricFogHas... macros in VolumetricFogCSCommon.hlsli test the same bits. */
	enum VolumetricFogInput : std::uint32_t
	{
		kFogDirectionalShadowMap = 1u << 0,
		kFogConservativeDepth = 1u << 1,
		kFogIBL = 1u << 2,
		kFogSkylighting = 1u << 3,
		kFogPrevConservativeDepth = 1u << 4,
		kFogLocalLights = 1u << 5,
		kFogLocalShadowCache = 1u << 6,
		kFogEngineLocalShadows = 1u << 7,
		kFogTerrainShadows = 1u << 8,
		kFogCloudShadows = 1u << 9,
		kFogPhysSkyTransmittance = 1u << 10,
		kFogPhysSkyShadowVolume = 1u << 11,
	};

	/** @brief The volumetric fog passes' constants, latched (the shaders' VolumetricFogConstants). */
	struct VolumetricFogCB
	{
		DirectX::XMUINT4 gridSizeAndFlags = {};
		float4 invGridSizeAndNearFade = {};
		float4 gridZParams = {};
		float4x4 clipToWorld = {};
		float4 frameJitterOffsets[16] = {};
		float4 historyParameters = {};  // x = near weight, y = miss sample count, z = far weight, w = unused
		float4 jitterParameters = {};   // x = LightScatteringSampleJitterMultiplier, y = StateFrameIndexMod8, zw = unused
		// The far grid continues from the near grid to the shared local range.
		DirectX::XMUINT4 farGridSizeAndFlags = {};
		float4 farInvGridSizeAndNearFade = {};
		float4 farGridZParams = {};
	};
	STATIC_ASSERT_ALIGNAS_16(VolumetricFogCB);

	/** @brief The two volumes' grid sizes (x, y, slices) and whether their conservative depth reduces a cell per thread group. */
	struct GridSizes
	{
		DirectX::XMUINT4 nearSize = {};
		DirectX::XMUINT4 farSize = {};
		bool nearGroupReduce = false;
		bool farGroupReduce = false;
	};

	/** @brief What a frame's constants depend on besides the settings: the inputs present and the history state. */
	struct ConstantInputs
	{
		GridSizes sizes;
		bool directionalShadow = false;
		bool depth = false;
		bool ibl = false;
		bool skylighting = false;
		bool localLights = false;
		bool localShadows = false;
		bool engineLocalShadows = false;
		// The world shadow inputs the scattering reads only while bound (flags 256 to 2048).
		bool terrainShadows = false;
		bool cloudShadows = false;
		bool physSkyTransmittance = false;
		bool physSkyShadowVolume = false;
		bool temporal = false;
		bool historyValid = false;
		bool historyValidFar = false;
		bool depthHistory = false;
		bool depthHistoryFar = false;
	};

	/** @brief The directional shadow map's comparison sampler, for this fog's passes and Atmosphere and Fog's. */
	static D3D11_SAMPLER_DESC ShadowSamplerDesc();

	/** @brief The local lights that drew shadow maps this frame (LightLimitFix::DrawnShadowLights). Atmosphere and Fog's volume reads the same data. */
	using EngineLocalShadows = std::array<LightLimitFix::LocalShadowData, LightLimitFix::SHADOW_MASK_CHANNEL_COUNT>;

	/** @brief The shadow map array EngineLocalShadows' lights index (kSHADOWMAPS), or null before the engine made it. */
	static ID3D11ShaderResourceView* EngineLocalShadowMaps();

private:
	friend class ExponentialHeightFogPasses;

	/** @brief The volumes' grid sizes for a_size (the area the grid covers) and the grid settings. */
	static GridSizes GridSizesFor(float2 a_size, uint32_t a_nearPixelSize, uint32_t a_nearSlices, uint32_t a_middlePixelSize, uint32_t a_middleSlices);

	/** @brief Whether the volumetric fog's volumes exist for these settings. */
	static bool VolumesOn(uint32_t a_enabled, uint32_t a_volumetricFogEnabled, float a_extinctionScale, float a_fogDensity, float a_fogDensity2);

	/** @brief The frame's volumetric fog constants; a_farGridEnabled says whether the far volume covers any depth. */
	VolumetricFogCB BuildConstants(const ConstantInputs& a_inputs, bool& a_farGridEnabled) const;

	/** @brief Shaders see height fog as disabled: an ENB preset replaces it without handing it back to CS, or the flat world map is open. */
	bool IsSuppressed() const;
	/** @brief The world map is open and the user chose not to draw height fog there. Accumulation is unaffected. */
	bool IsHiddenInWorldMap() const;
};
