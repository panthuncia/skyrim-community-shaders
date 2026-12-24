#pragma once

#include "RealRain/TextureFootprint.h"
#include "Snapshot/FrameSnapshot.h"

#include <winrt/base.h>

/**
 * @brief Rain as real rain looks: refractive drops near the camera (the engine's rain volume, redrawn for density), rain
 * shells that hold the streaks and haze of the drops beyond it, wind gusts that sweep sheets of rain past, and distant
 * curtains hanging from thunderstorm clouds. While Effects 11 is active its preset owns the [RAIN] settings and supplies
 * the raindrop texture.
 */
struct RealRain : Feature
{
	virtual bool IsCore() const override { return true; }

	virtual inline std::string GetName() override { return "Real Rain"; }
	virtual std::string GetDisplayName() override { return T("feature.real_rain.name", "Real Rain"); }
	virtual inline std::string GetShortName() override { return "RealRain"; }
	virtual LegacyNames GetLegacyNames() const override { return { "Rain Refraction", "RainRefraction" }; }
	virtual inline std::string_view GetShaderDefineName() override { return "REAL_RAIN"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSky; }
	static constexpr UINT kRaindropTextureSlot = 80;  ///< Mirrors TexRaindropNormals in Particle.hlsl
	virtual bool HasShaderDefine(RE::BSShader::Type a_type) override;

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.real_rain.description", "Rain as real rain looks: refractive drops up close, the streaks and haze of the rain beyond them, gusts and storm curtains."),
			{ T("feature.real_rain.key_feature_1", "Refractive drops sized and falling as real rain, with Fresnel reflections from Dynamic Cubemaps"),
				T("feature.real_rain.key_feature_2", "Rain shells that fill the air with the streaks and grey veil of real rain"),
				T("feature.real_rain.key_feature_3", "Wind gusts that sweep sheets of rain past, and rain curtains hanging from thunderstorm clouds"),
				T("feature.real_rain.key_feature_4", "Driven by the Effects 11 preset and its enbraindrops.png while Effects 11 is active") } };
	}

	// Drops
	static constexpr float kMinMotionStretch = 0.01f;
	static constexpr float kMaxMotionStretch = 3.0f;
	/** @brief Drop fall speeds are multiples of 1 / kFallSpeedSteps of the reference drop's. Mirrors Raindrop::SpeedSteps in Raindrop.hlsli. */
	static constexpr int kFallSpeedSteps = 8;
	static constexpr float kMinVisibility = 1.0f;
	/** @brief High because daylight needs much more gain than night for drops to show against a bright backdrop. */
	static constexpr float kMaxRainVisibility = 256.0f;
	/** @brief Range of the overall multiplier on Rain Visibility, so one setting scales every time of day's value. */
	static constexpr float kMinRainVisibilityFactor = 0.25f;
	static constexpr float kMaxRainVisibilityFactor = 16.0f;
	/** @brief Range of the contrast between the ground and sky seen through a drop; 1 is physical. */
	static constexpr float kMinRainContrast = 1.0f;
	static constexpr float kMaxRainContrast = 3.0f;
	static constexpr int kMaxDropDensity = 16;
	static constexpr float kMinRainRate = 0.5f;
	static constexpr float kMaxRainRate = 100.0f;
	/** @brief Rain rate in mm/h (heavy rain) at which exactly DropDensity copies are drawn. */
	static constexpr float kReferenceRainRate = 25.0f;
	/** @brief Clamp for a weather's precipitation density; vanilla uses 1 for rain and 2 for storms. */
	static constexpr float kMaxWeatherDensity = 10.0f;

	// Shells
	/** @brief Above this the shell streaks merge into a flat grey sheet. */
	static constexpr float kMaxShellVisibility = 6.0f;
	static constexpr float kMinShellDensity = 0.05f;
	static constexpr float kMaxShellDensity = 1.0f;

	// Gusts and curtains
	static constexpr float kMaxWindGusts = 2.0f;
	/** @brief Range of the multiplier on how far the wind drives the rain sideways. */
	static constexpr float kMinWindSensitivity = 0.25f;
	static constexpr float kMaxWindSensitivity = 4.0f;
	/** @brief Share of gust squares that hold a curtain, at Curtain Amount 1: a few distinct shafts in view. */
	static constexpr float kCurtainChance = 0.08f;
	static constexpr float kMinCurtainAmount = 0.25f;
	/** @brief kCurtainChance times this stays below Raindrop::GustChance, so curtains are always the strongest sheets. */
	static constexpr float kMaxCurtainAmount = 2.6f;
	static constexpr float kMinCurtainStrength = 2.0f;
	/** @brief Solid, dark curtain cores; the default 10 gives distinct shafts the landscape still shows through. */
	static constexpr float kMaxCurtainStrength = 60.0f;
	/** @brief Weather wind (0-1) over which gusts ramp from none to full: vanilla rain sits near the start, storms near the end. */
	static constexpr float kCalmWind = 0.08f;
	static constexpr float kGustyWind = 0.23f;

	// Lights
	static constexpr uint kMaxRainLights = 8;           ///< Brightest lights at the camera that light the drops. Mirrors MaxLights in DropLight.hlsli
	static constexpr float kMinLightSoftening = 49.0f;  ///< Game units^2 (~10 cm). Mirrors MinLightDistanceSq in DropLight.hlsli
	static constexpr float kLightFadeTime = 0.3f;       ///< Real s a light takes to fade into or out of the list
	static constexpr float kLightHysteresis = 1.25f;    ///< How many times a held light's rank another must beat to take its place

	// Wind and motion
	/** @brief m/s per unit of weather wind (0-1): vanilla rain is ~6 m/s, storms ~12. */
	static constexpr float kWindSpeedScale = 60.0f;
	/** @brief Max storm wind swing from the weather's direction, radians (50 degrees). */
	static constexpr float kStormVeer = 0.87f;
	/** @brief Sideways push in m/s from a full-strength gust at a fresh sheet's middle: ~20 degree lean on heavy drops. */
	static constexpr float kGustPushSpeed = 4.0f;
	/** @brief Seconds for drops to pick up or lose a gust's push, so they ease in rather than snapping at the sheet's edge. */
	static constexpr float kGustPushResponse = 1.5f;
	/** @brief Seconds over which the camera velocity is eased. Used for streak shape and for predicting drops above the anchor height. */
	static constexpr float kCameraVelocityResponse = 1.0f;
	/** @brief m/s: a faster camera step is a teleport (fast travel, coc, a cut) and isn't counted as motion. */
	static constexpr float kMaxCameraSpeed = 50.0f;
	/** @brief Motion history samples per real second. */
	static constexpr float kMotionHistoryRate = 30.0f;
	/** @brief Motion history length in samples (~34 s), enough for the slowest drop to fall through the shells. */
	static constexpr UINT kMotionHistorySize = 1024;
	/** @brief Real s half-width of the window the drift rate is averaged over. Mirrors RainLayers::SlopeWindow in Layers.hlsl. */
	static constexpr float kSlopeWindow = 0.25f;
	/**
	 * @brief The averaged rate bends where either end of its window crosses a history sample, half a sample off the samples
	 * themselves when the window spans a whole number and a half of samples: the table steps half a sample so it holds
	 * every bend.
	 */
	static constexpr UINT kDriftStepsPerWindow = 15;
	static_assert(kSlopeWindow * 2.0f * kMotionHistoryRate == static_cast<float>(kDriftStepsPerWindow));
	/** @brief Entries in the drift table, reaching a window past the oldest sample. Mirrors RainLayers::DriftTableSize in Layers.hlsl. */
	static constexpr UINT kDriftTableSize = 2 * kMotionHistorySize + 2 * kDriftStepsPerWindow + 2;
	/**
	 * @brief Share of the wind speed the rain drifts at; wind near the ground is slower than the weather's. Drops get
	 * pushed by whatever the engine's own drift lacks.
	 */
	static constexpr float kWindDriftShare = 0.6f;

	/**
	 * @brief User settings. Enable, MotionStretch and MotionTransparency mirror Effects 11's [RAIN] keys, which replace
	 * them while it's active; the rest apply in both modes. Scene settings can override any of them per weather.
	 */
	struct Settings
	{
		bool Enable = false;
		float MotionStretch = 0.9f;
		float MotionTransparency = 0.0f;
		bool Layers = false;                ///< Draw the rain shells, which hold the drops beyond the engine's rain volume. GPU intensive
		bool Gusts = false;                 ///< Gather rain into sheets that sweep past; costs GPU time in the shells
		bool Curtains = false;              ///< Distant rain curtains in thunderstorms; needs Gusts
		float RainRate = 12.5f;             ///< mm/h at weather precipitation density 1; scaled by the weather's density
		float RainVisibility = 48.0f;       ///< Opacity gain on near drops; 1 is physical. Scene Manager sets it per time of day
		float RainVisibilityFactor = 1.0f;  ///< Multiplies Rain Visibility at every time of day
		float RainContrast = 1.5f;          ///< Contrast between the ground and sky a drop shows; 1 is physical
		int DropDensity = 8;                ///< Rain volume copies at kReferenceRainRate, including the engine's own
		float ShellVisibility = 2.0f;       ///< Opacity gain on shell streaks; 1 is physical. Scene Manager sets it per time of day
		float ShellDensity = 0.25f;         ///< Share of real rain's drop count the shells draw
		int ShellQuality = 2;               ///< 0 low, 1 medium, 2 high: how many streaks a shell pixel tests per drop size
		float WindGusts = 1.0f;             ///< Gust strength; scaled by the weather's wind
		float WindSensitivity = 1.0f;       ///< Multiplies how far the wind and gusts drive the rain sideways
		float CurtainAmount = 1.0f;         ///< Number of curtains relative to the default
		float CurtainStrength = 10.0f;      ///< Times the weather's rain a curtain's core holds
	} settings;

	/** @brief The wind the rain moves with. GetWind() is the only place it's read, so a wind feature can replace its body. */
	struct Wind
	{
		float2 direction{ 1.0f, 0.0f };  ///< Unit vector the wind blows towards, in world xy
		float speed = 0.0f;              ///< m/s
		float2 mean{ 1.0f, 0.0f };       ///< Unit mean direction the storm swings about
		float veer = 0.0f;               ///< Swing amplitude, radians: direction = mean turned by veer * StormSwing(gust time)
	};

	/** @brief Storm wind swing at a gust time, -1 to 1; two incommensurate 10-25 s periods. Mirrors Raindrop::StormSwing. */
	static float StormSwing(float a_time)
	{
		return 0.6f * std::sin(a_time * 0.27f) + 0.4f * std::sin(a_time * 0.63f + 1.3f);
	}

	/** @brief What a weather gives the rain. */
	struct WeatherRain
	{
		float density = 0.0f;  ///< Precipitation density; 0 without rain
		float storm = 0.0f;    ///< 1 with thunder and lightning
		float wind = 0.0f;     ///< Wind speed, 0-1
		bool operator==(const WeatherRain&) const = default;
	};

	/** @brief The weather's sky and vanilla cloud colours, as the game holds them. */
	struct SkyColors
	{
		bool full = false;  ///< The sky is drawn whole (exteriors); the colours are only read then
		RE::NiColor upper{};
		RE::NiColor horizon{};
		RE::NiColor cloud{};      ///< Cloud layers' mean colour
		float cloudCover = 0.0f;  ///< Share of the sky they cover, 0-1
		bool operator==(const SkyColors&) const = default;
	};

	/** @brief A scene light that lights the drops, as the game holds it. */
	struct RainLight
	{
		std::uintptr_t key = 0;  ///< Its NiLight's address; compared only, as the light may be gone
		RE::NiPoint3 position{};
		RE::NiColor diffuse{};
		float fade = 0.0f;
		float softening = 0.0f;  ///< Squared softening of its falloff, game units^2
		bool lane = false;       ///< Its values are the simulation step's, not the main thread's
		bool operator==(const RainLight&) const = default;
	};
	/** @brief Lights a capture takes: more than the list holds, so a held light stays known while others outrank it. */
	static constexpr std::uint32_t kMaxCandidateLights = 24;

	/** @brief The game's values the rain needs, captured on the game thread. */
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::RealRain;

		bool raining = false;  ///< A rain emitter draws; what follows is only filled then
		WeatherRain weather{};
		SkyColors sky{};
		float gameRate = 0.0f;        ///< Game seconds per real second; 0 while the game stands still
		RE::NiPoint3 windVelocity{};  ///< The emitter's wind, game units per game second
		RE::NiPoint3 velocity{};      ///< Its whole drift
		float cubeSize = 0.0f;        ///< Rain volume size, game units
		std::uint32_t lightCount = 0;
		std::array<RainLight, kMaxCandidateLights> lights{};
		bool operator==(const Block&) const = default;
	};

	/** @brief What one drawn frame's update takes from the snapshot. */
	struct FrameInputs
	{
		bool raining = false;
		WeatherRain weather{};
		SkyColors sky{};
		bool wind = false;  ///< windAngle and windSpeed hold the sky's
		float windAngle = 0.0f;
		float windSpeed = 0.0f;
		float gameSeconds = 0.0f;  ///< Game time since the last drawn frame
		float realSeconds = 0.0f;
		RE::NiPoint3 eye{};      ///< World camera the frame draws with
		bool cameraCut = false;  ///< The camera doesn't continue the last frame's
		std::vector<RainLight> lights;
	};

	/** @brief Feature buffer. Mirrors RealRainSettings in SharedData.hlsli. Enable is cleared without a raindrop texture or blend state. */
	struct PerFrame
	{
		uint Enable;
		float MotionStretch;
		float MotionTransparency;
		float FallPhase;                     ///< Reference drop's total fall, wrapped over kFallSpeedSteps rain volumes
		float4 TextureBounds{ 0, 0, 1, 1 };  ///< UV rectangle of the raindrop texture's alpha coverage
		float2 TextureRadiusScale{ 1, 1 };   ///< Billboard half-extents per unit drop radius
		float RainVisibility;
		float ShellVisibility;
		float4 DropVelocity{};  ///< xy: engine wind drift, z: reference drop fall, game units per real second; w: 1 once measured
		float RainRate;         ///< mm/h, after weather scaling
		float ShellDensity;
		float Storminess;                        ///< 0 steady rain, 1 thunderstorm drop sizes; blends through weather transitions
		float CurtainChance;                     ///< Share of gust squares whose sheet is a curtain
		float4 Gust{};                           ///< xy: air drift with the wind, m; z: gust time, game s; w: gust strength
		float4 Wind{};                           ///< xy: direction the wind blows towards; z: speed, m/s; w: gust at the camera (1 = mean)
		float4 GustPush{};                       ///< xy: drop push so far, wrapped over the rain volume, game units; zw: its velocity, game units/s
		float4 WindSwing{};                      ///< xy: mean wind direction; z: storm swing amplitude, radians; w: unused
		float4 CameraVelocity{};                 ///< xy: eased horizontal camera velocity, game units per real second; zw: unused
		float4 MotionHistory{};                  ///< x: real s since the newest history sample; y: samples per real s; z: samples filled; w: unused
		float4 SkyUpper{};                       ///< rgb: weather's upper sky colour, working space; w: 1 when set (exteriors)
		float4 SkyHorizon{};                     ///< rgb: weather's horizon colour, working space; w: unused
		float4 CloudColor{};                     ///< rgb: vanilla cloud layers' mean colour, working space; w: their cover, 0-1
		uint LightCount = 0;                     ///< Lights in LightPosition and LightColor
		float CurtainStrength = 0.0f;            ///< Times the weather's rain a curtain's core holds
		float ShellOverlap = 3.0f;               ///< Streaks a near shell pixel tests per drop size; the far shell tests one fewer
		float RainContrast = 1.0f;               ///< Contrast between the ground and sky a near drop shows; 1 is physical
		float4 ShellClasses[3]{};                ///< Rain shells' drop size classes: x: fall speed scale; y: cross-section, m^2/m^3; z: drops per m^3; w: diameter span
		float4 ShellRain{};                      ///< x: drop size distribution slope, 1/mm; y: all shell classes' cross-section, m^2/m^3; zw: unused
		float4 LightPosition[kMaxRainLights]{};  ///< xyz: world position, game units; w: falloff softening, game units^2
		float4 LightColor[kMaxRainLights]{};     ///< rgb: colour, working space; w: fade
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);

	/** @brief A loaded raindrop texture, or the reason it failed to load. */
	struct RaindropTexture
	{
		winrt::com_ptr<ID3D11ShaderResourceView> srv;
		RealRainTexture::Footprint footprint;
		std::string status;  ///< Failure reason; empty when loaded
	};

	RaindropTexture defaultRaindrops;  ///< Bundled with the feature
	RaindropTexture presetRaindrops;   ///< enbraindrops.png from the Effects 11 preset

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;
	/** @brief Loads the bundled default raindrop texture and sets up the shells' and curtains' graph passes. */
	virtual void SetupResources() override;
	virtual void PostPostLoad() override;
	/** @brief Notes what the shells and curtains need for their next frame revision. */
	virtual void Prepass() override;
	/** @brief Fills Block from the game. Game thread. */
	static void Capture(Snapshot::Builder& a_builder);

	/** @brief This frame's feature buffer; the [RAIN] values come from Effects 11 while IsManagedByENB(). */
	PerFrame GetCommonBufferData();
	/** @brief The last feature buffer GetCommonBufferData made. Render thread. */
	const PerFrame& GetFrame() const { return perFrameCache; }
	/** @brief Real seconds the last drawn frame's rain moved by; 0 while the game stands still. Render thread. */
	float GetFrameSeconds() const { return frameSeconds; }
	/** @brief The shells' drift table for this frame, valid until the next call. Render thread. */
	std::span<const float4> BuildDriftTable();
	/** @brief How many times the near rain volume is drawn for DropDensity at the rain rate, the engine's own included. */
	std::uint32_t GetDropCopies() const;
	/** @brief The refractive drops' alpha blending. Null if it failed to create. */
	ID3D11BlendState* GetBlendState() const { return alphaBlendState.get(); }
	/** @brief Why refractive rain cannot be drawn, for the menus: the rendering mode, or the bundled texture's failure. Empty when it can. */
	std::string UnavailableReason() const;
	/** @brief True while Effects 11 is active and owns the [RAIN] settings. */
	bool IsManagedByENB() const;
	/** @brief The preset's raindrop texture under Effects 11 if loaded, else the bundled one; null if neither loaded. */
	ID3D11ShaderResourceView* GetRaindropSRV() const;
	/** @brief Loads enbraindrops.png from the Effects 11 preset folder; called whenever a preset is applied. */
	void LoadPresetRaindrops(const std::filesystem::path& a_presetPath);

	/**
	 * @brief Fills driftTableUpload from the motion history and a_data's drop and camera velocities. The shells read
	 * each drop's path and lean from it at the drop's fall time, one interpolated lookup instead of three history walks.
	 */
	void UpdateDriftTable(const PerFrame& a_data);
	virtual void ClearShaderCache() override;

private:
	/** @brief This frame's inputs from the snapshot and the presentation clock; also steps the drops' fall. */
	FrameInputs SnapshotInputs();
	/** @brief The lights that light the drops most at a_eye, unsorted, and how many. Game thread. */
	static std::uint32_t CollectRainLights(const RE::NiPoint3& a_eye, std::span<RainLight> a_out);
	/** @brief Fall speed of the reference drop, game units per second. Mirrors Raindrop::TerminalVelocity(ReferenceDiameter). */
	static float ReferenceFallSpeed()
	{
		static const float speed = (9.65f - 10.3f * std::exp(-0.6f * 0.92f)) / Util::Units::GAME_UNIT_TO_M;
		return speed;
	}
	/**
	 * @brief Sets the drops' velocity from the emitter's own, and advances their fall by a_gameSeconds.
	 * @param a_velocity Sideways drift, game units per game second.
	 */
	void SetDropVelocity(const RE::NiPoint3& a_velocity, float a_cubeSize, float a_gameSeconds);
	/**
	 * @brief The weather's wind direction and speed, swinging back and forth in storms.
	 * @param a_gustiness Gust strength, 0 to WindGusts; scales the storm swing.
	 */
	Wind GetWind(const FrameInputs& a_inputs, float a_gustiness) const;
	/**
	 * @brief Advances the air drift and gust clock one frame, and reads the gust at the camera: its rain multiplier and
	 * its sideways push on the drops.
	 * @param a_gustiness Gust strength, 0 to WindGusts.
	 */
	void UpdateGusts(const FrameInputs& a_inputs, const Wind& a_wind, float a_gustiness);
	/** @brief Eases cameraVelocity towards the camera's horizontal motion since last frame, skipping teleports. */
	void MeasureCameraVelocity(const FrameInputs& a_inputs);
	/**
	 * @brief Fills the buffer's light list with the scene lights that light the drops most at the camera. Once a frame:
	 * lights fade in and out of the list over kLightFadeTime instead of popping, and a light in the list keeps its place
	 * until another outranks it by kLightHysteresis, so near-equal lights don't trade places every frame.
	 * Positions are stored in world space: the shaders subtract the camera they draw with, as the camera cached when this
	 * runs may be another one (reflections, the first-person arms).
	 */
	void SelectRainLights(PerFrame& a_data, const FrameInputs& a_inputs);
	/** @brief Fills the buffer's weather sky and vanilla cloud colours, the drops' background without Physical Sky. */
	static void SetSkyColors(PerFrame& a_data, const SkyColors& a_sky);
	/** @brief Integrates the drops' horizontal motion relative to the camera and records it in the motion history. */
	void UpdateMotionHistory(const FrameInputs& a_inputs);

	/// Element 0 is 0 (now), element k the drops' relative travel since sample k - 1; past the filled samples it repeats the oldest
	std::array<float2, kMotionHistorySize + 1> motionHistoryUpload{};
	/// The drops' travel relative to the camera since each table time (xy) and its rate averaged over kSlopeWindow
	/// (zw). Entry 0 is kSlopeWindow ahead of now; from entry 1, a window before the newest sample, entries are half a
	/// sample apart
	std::array<float4, kDriftTableSize> driftTableUpload{};
	std::atomic_bool layerRecompileRequested{ false };  ///< Set by ClearShaderCache, which the file watcher calls off the render thread

	winrt::com_ptr<ID3D11BlendState> alphaBlendState;

	// Cached: the feature buffer is rebuilt several times per frame
	PerFrame perFrameCache{};
	WeatherRain weatherRain{};  ///< The weather behind perFrameCache, for the debug section
	Util::FrameChecker perFrameCacheChecker;

	// Rain motion, taken from the emitter
	float4 dropVelocity{};
	double fallPhase = 0.0;
	double gustDrift[2]{};              ///< Air drift with the wind, m; carries the gusts
	double gustTime = 0.0;              ///< Gust clock, game s; also drives the storm swing
	float cameraGust = 1.0f;            ///< Gust at the camera, 1 = mean
	float2 gustPushVelocity{};          ///< Sideways push on the drops, game units/s
	float pushedSheets = 0.0f;          ///< Sheet over the camera, eased over kGustPushResponse
	double gustPush[2]{};               ///< Push so far, wrapped over the rain volume, game units
	float rainCubeSize = 0.0f;          ///< Rain volume size, game units; 0 until measured
	double lastGameTime = -1.0;         ///< Presented game time of the last drawn frame; negative before the first
	float frameSeconds = 0.0f;          ///< Real seconds the last drawn frame moved by
	float gameRate = 1.0f;              ///< Game seconds per real second while the game last ran
	RE::NiPoint3 lastCameraPosition{};  ///< Camera position the shaders saw last frame
	float2 cameraVelocity{};            ///< Horizontal camera velocity eased over kCameraVelocityResponse, game units per real second
	bool hasLastCameraPosition = false;

	/// A light in the rain's list, kept across frames so it can fade in and out
	struct RainLightSlot
	{
		std::uintptr_t key = 0;  ///< Identifies the light (RainLight::key)
		float weight = 0.0f;     ///< How far it has faded in, 0-1
		float4 position{};       ///< Last seen, so a light that disappears fades out where it was
		float4 color{};          ///< Last seen
	};
	std::array<RainLightSlot, kMaxRainLights> rainLights{};
	uint rainLightCount = 0;
	float2 cameraStep{};  ///< Camera displacement this frame, game units; 0 on a teleport
	bool motionHistoryReset = true;
	double motionTravel[2]{};                                               ///< Drops' horizontal travel relative to the camera so far, game units
	std::array<std::array<double, 2>, kMotionHistorySize> motionHistory{};  ///< motionTravel at each sample, ring
	UINT motionHistoryHead = 0;
	UINT motionHistoryCount = 0;
	float motionHistoryAge = 0.0f;  ///< Real s since the newest sample
};
