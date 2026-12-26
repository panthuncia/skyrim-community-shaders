#pragma once

#include "Buffer.h"
#include "RenderGraph/ConstantFields.h"
#include "Utils/Setting.h"

// The constants' field list, which the shaders include too.
#include "../../features/Screen Space GI/Shaders/ScreenSpaceGI/Constants.hlsli"

struct ScreenSpaceGI : Feature
{
private:
	static constexpr std::string_view MOD_ID = "130375";

public:
	/** @brief Binds the shape settings to their frame variables. The global is the only instance. */
	ScreenSpaceGI();

	virtual inline std::string GetName() override { return "Screen Space GI"; }
	virtual std::string GetDisplayName() override { return T("feature.screen_space_gi.name", "Screen Space GI"); }
	virtual inline std::string GetShortName() override { return "ScreenSpaceGI"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	/** @brief Returns a localized description and list of key features for the UI summary panel. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		std::string desc = T("feature.screen_space_gi.description", "Screen Space Global Illumination adds realistic indirect lighting and ambient occlusion to the game. This technique simulates how light bounces off surfaces to illuminate other objects naturally.");
		return { desc,
			{ T("feature.screen_space_gi.key_feature_1", "Realistic indirect lighting"),
				T("feature.screen_space_gi.key_feature_2", "Enhanced ambient occlusion"),
				T("feature.screen_space_gi.key_feature_3", "Improved visual depth and atmosphere"),
				T("feature.screen_space_gi.key_feature_4", "Temporal denoising for smooth results"),
				T("feature.screen_space_gi.key_feature_5", "Configurable quality and performance settings") } };
	}

	/** @brief Resets all settings to their default values. */
	virtual void RestoreDefaultSettings() override;
	/** @brief Draws the ImGui settings UI with quality presets, visual parameters, and denoising options. */
	virtual void DrawSettings() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	/** @brief The quality presets of the menu's buttons. */
	enum class Preset
	{
		AOOnly,
		Low,
		Standard,
		Extreme,
		Reference,
	};

	/** @brief Writes a preset's settings, as its menu button does. */
	void ApplyPreset(Preset a_preset);

	/** @brief Whether this frame's composite takes the specular GI texture: the adopted value of its setting. */
	bool FrameSpecularGI() const;

	/** @brief What the feature decided and from what, for a diagnostic capture. Render thread. */
	std::string DescribeState() const;
	/** @brief Registers the loading screen listener that resets the temporal history. */
	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;
	/** @brief Declares the graph passes, their textures and programs. */
	virtual void SetupResources() override;
	/** @brief Writes the Vanilla SSAO setting to the engine's toggle, on the game thread. */
	void ApplyVanillaSSAO();
	std::optional<bool> vanillaSSAO;  // the setting Prepass last applied. Render owner
	/** @brief Before the DeferredPasses anchor: applies the Vanilla SSAO setting and notes new engine inputs. */
	virtual void Prepass() override;
	/** @brief Resets the temporal history. */
	virtual void ClearShaderCache() override;
	// Loading screen radiance decays at only 1/MaxAccumFrames per frame, bleeding the old scene
	// into the new one for some frames.
	std::atomic<bool> queuedResetHistory{ true };
	// Each reset the render thread takes from queuedResetHistory. The history textures are declared on it, so a reset
	// is a new version of each, born zero. Not a saved setting.
	CS::Setting<std::uint32_t> historyResets = 0;

	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;

		static bool Register();
	};

	/** @brief The shape settings are CS::Setting: they set the programs, textures and client. */
	struct Settings
	{
		CS::Setting<bool> Enabled = true;
		CS::Setting<bool> EnableGI = true;
		CS::Setting<bool> EnableExperimentalSpecularGI = false;
		bool EnableVanillaSSAO = false;
		// performance/quality
		uint NumSlices = 4u;
		uint NumSteps = 8u;
		CS::Setting<int> ResolutionMode = 1;  // 0-full, 1-half, 2-quarter - DBF default
		// visual
		float MinScreenRadius = 0.01f;
		float AORadius = 256.f;
		float GIRadius = 256.f;
		float Thickness = 32.f;
		float2 DepthFadeRange = { 4e4, 5e4 };
		// gi
		float GISaturation = 0.8f;
		float GIDistanceCompensation = 0.f;
		// mix
		float AOPower = 1.0f;
		float GIStrength = 1.0f;
		// denoise
		CS::Setting<bool> EnableTemporalDenoiser = true;
		CS::Setting<bool> EnableBlur = true;
		float DepthDisocclusion = .1f;
		float NormalDisocclusion = .1f;
		uint MaxAccumFrames = 16;
		float BlurRadius = 2.f;
		float DistanceNormalisation = 2.f;
	} settings;

	struct SSGICB
	{
		SSGI_CONSTANT_FIELDS(CONSTANT_FIELD, CONSTANT_FIELD_ARRAY)
	};

	/**
	 * @brief This frame's constants for textures of a_texDim, once per frame: it also keeps the camera for the next frame's
	 * reprojection. a_frameDim is the render size. a_historyValid: the last frame's result fits this one.
	 */
	SSGICB BuildConstants(float2 a_texDim, float2 a_frameDim, bool a_historyValid);
	float4x4 prevInvView = {};
};

CS_ASSERT_CONSTANT_LAYOUT(ScreenSpaceGI::SSGICB, SSGI_CONSTANT_FIELDS);
