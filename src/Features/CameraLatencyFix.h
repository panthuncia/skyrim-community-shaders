#pragma once

#include "Feature.h"
#include "Utils/Setting.h"

/**
* @brief Camera Latency Fix: shortens the time from a mouse or stick move to the picture that shows it.
*
* Two parts, always on for players. Developer Mode can turn each off until the game closes:
* - Early poll: the engine polls input late in an update, so the next update reads it and its camera shows it one update
*   later still. The poll moves to the start of the player's update, which saves one update (CameraLatencyFix/UpdateChain.h).
* - Late look: CS applies look input to the camera itself at the early poll, and each render turns the snapshot's camera
*   to CS's angles plus the look input read since (CameraLatencyFix/LateLook.h). Third person's yaw can be unlocked from the
*   character's heading (a setting, and always with True Directional Movement, whose camera CS replaces).
*
* Community Shaders reads the mouse and gamepad on the input thread (Input/InputThread.h). Its mouse source is a setting: Raw Input (default)
* or the game's DirectInput mouse read by the thread at 1 kHz.
*/
struct CameraLatencyFix : Feature
{
	/** @brief Binds the settings the game and render sides read. */
	CameraLatencyFix();

	virtual inline std::string GetName() override { return "Camera Latency Fix"; }
	virtual std::string GetDisplayName() override { return T("feature.camera_latency_fix.name", "Camera Latency Fix"); }
	virtual inline std::string GetShortName() override { return "CameraLatencyFix"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kUtility; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.camera_latency_fix.description", "Shows mouse and gamepad look sooner. Reads input earlier in each game update and turns each rendered frame by the look input the game has not shown yet."),
			{ T("feature.camera_latency_fix.key_feature_1", "Early input poll: one game update less look latency"),
				T("feature.camera_latency_fix.key_feature_2", "Late look: the view follows the mouse at the render rate"),
				T("feature.camera_latency_fix.key_feature_3", "Third-person camera turning free of the character, for True Directional Movement") } };
	}

	virtual bool IsCore() const override { return true; }
	/** @brief Without it the view turns at the game's update rate, below the render rate, which looks like stutter. */
	virtual bool IsAlwaysEnabled() const override { return true; }
	virtual BootToggleLock GetBootToggleLock() const override;

	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;
	/** @brief The two parts' switches, for the Developer page. */
	void DrawDeveloperOptions();

	/** @brief Installs the early poll, the input tap and the look capture. */
	virtual void PostPostLoad() override;

	virtual void SaveSettings(json& o_json) override;
	virtual void LoadSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	struct Settings
	{
		CS::Setting<bool> UnlockThirdPersonYaw = false;  // with late look: third person's yaw input turns the camera alone (on with TDM)
		CS::Setting<bool> RawInput = true;               // the input thread reads the mouse with Raw Input; off, with DirectInput at 1 kHz
	} settings;

	// Developer options. They are no part of Settings, so no settings file, preset or scene rule can turn them off.
	CS::Setting<bool> earlyPoll = true;  // poll input at the start of the player's update
	CS::Setting<bool> lateLook = true;   // CS applies look input and turns each render by the input read since
};
