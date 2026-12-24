#pragma once

#include <array>

#include "Effects/ENBAdaptation.h"
#include "Effects/ENBBloom.h"
#include "Effects/ENBDepthOfField.h"
#include "Effects/ENBEffect.h"
#include "Effects/ENBEffectPostPass.h"
#include "Effects/ENBLens.h"
#include "Features/Effects11.h"

enum class TimeOfDay1Index : int
{
	Dawn,
	Sunrise,
	Day,
	Sunset
};

enum class TimeOfDay2Index : int
{
	Dusk,
	Night,
	InteriorDay,
	InteriorNight
};

enum class TimeOfDayFactorIndex : int
{
	Dawn,
	Sunrise,
	Day,
	Sunset,
	Dusk,
	Night,
	Count
};

class EffectManager
{
public:
	static EffectManager& GetSingleton();

	// Lifecycle
	void Initialize();

	void Apply();
	void Load();
	/** @brief Saves every effect. @return False when any write failed. */
	bool Save();

	void RegisterSettings();

	// Common variable management
	void UpdateCommonVariablesForEffect(Effect& effect);

public:
	ENBDepthOfField enbDepthOfField;
	ENBBloom enbBloom;
	ENBLens enbLens;
	ENBAdaptation enbAdaptation;
	ENBEffect enbEffect;
	ENBEffectPostPass enbEffectPostPass;

	/** @brief Every preset effect, in execution order. */
	auto AllEffects() { return std::to_array<EffectBase*>({ &enbDepthOfField, &enbBloom, &enbLens, &enbAdaptation, &enbEffect, &enbEffectPostPass }); }

	// Common variable data (updated once, applied to all effects)
	struct CommonVariableData
	{
		float timer[4];
		float weather[4];     // x/y = current/outgoing weather form IDs (mod index stripped, location-mapped), z = transition, w = game hour
		float enbWeather[4];  // ENB SDK "Weather": x/y = [WEATHERnnn] indices of those weathers (0 = not listed), z/w as weather
		float timeOfDay1[4];
		float timeOfDay2[4];
		float eNightDayFactor;
		float eInteriorFactor;
		float fieldOfView;
		float tempInfo1[4];
		float tempInfo2[4];
		float lightParameters[4];
	} commonData;
	/** @brief Effective weather IDs; commonData.weather mirrors them as floats, which can't hold every form ID exactly. */
	uint32_t currentWeatherID = 0;
	uint32_t previousWeatherID = 0;
	uint32_t frameCount = 0;

	void UpdateCommonData();
	/**
	 * @brief The time-of-day factors (timeOfDay1, timeOfDay2, eNightDayFactor, eInteriorFactor) for a snapshot's sky. Any thread:
	 * native's game side computes its own from the snapshot it last built.
	 */
	void TimeOfDayInto(const Effects11::Block& a_frame, bool a_interior, CommonVariableData& a_out) const;

	struct SettingIDs
	{
		uint32_t useBloom = 0xFFFFFFFF;
		uint32_t useLens = 0xFFFFFFFF;
		uint32_t useAdaptation = 0xFFFFFFFF;
		uint32_t useDepthOfField = 0xFFFFFFFF;
		uint32_t usePostPass = 0xFFFFFFFF;

		uint32_t enableMultipleWeathers = 0xFFFFFFFF;
		uint32_t enableLocationWeather = 0xFFFFFFFF;

		uint32_t nightTime = 0xFFFFFFFF;
		uint32_t sunriseTime = 0xFFFFFFFF;
		uint32_t dawnDuration = 0xFFFFFFFF;
		uint32_t dayTime = 0xFFFFFFFF;
		uint32_t sunsetTime = 0xFFFFFFFF;
		uint32_t duskDuration = 0xFFFFFFFF;

		uint32_t brightness = 0xFFFFFFFF;
		uint32_t gammaCurve = 0xFFFFFFFF;

		uint32_t enableRain = 0xFFFFFFFF;
	} ids;

	const CommonVariableData& GetCommonData() const { return commonData; }
	/** @brief The weather that dominates the current blend; weather-separated edits are written to it. */
	uint32_t GetDominantWeatherID() const { return commonData.weather[2] > 0.5f ? currentWeatherID : previousWeatherID; }

	bool IsInitialized() const { return initialized; }

	/** @brief True when a usable preset is present; enbeffect.fx is required, so its absence means no preset.
		Effects11 must stay fully inert in that case, leaving the image untouched. */
	bool IsPresetLoaded() const { return enbEffect.IsCompiled(); }

	bool performanceMode = false;

	/**
	 * @brief Writes this frame's values into the effect's variables: weather and time-of-day blending, the common ENB variables, the
	 * extern bindings and the effect's own. The ORG FX runtime copies the values into its passes' regions.
	 */
	void UpdateEffectValues(EffectBase& effect);

	/** @brief True if the effect is compiled and its enable setting (if any) is on. */
	bool WillEffectRun(EffectBase& effect, uint32_t enableSettingID);

	// Error reporting for overlay display
	uint32_t GetFailedEffectCount() const;
	std::vector<std::string> GetAllErrors() const;

private:
	/** @brief Logs the resolved preset location, or why no preset is in use. */
	void LogPresetStatus() const;

	/** @brief Fills ENB tempInfo1 (cursor position, menu flag, button mask) and tempInfo2 (last left/right click). */
	void UpdateCursorData();
	/** @brief Fills ENB LightParameters with the sun's screen position in NDC (xy, -1..1, y up) and visibility (w). */
	void UpdateLightParameters();
	bool initialized = false;

	float averageFps = 60.0f;
	float cursorPosition[2] = { 0.5f, 0.5f };
	float lastLeftClick[2] = { 0.5f, 0.5f };
	float lastRightClick[2] = { 0.5f, 0.5f };
};
