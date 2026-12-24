#pragma once

#include "Feature.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * @brief Graphics API: which API Community Shaders runs the game on. The choice takes effect at the next start.
 *
 * - Vulkan: the render graph makes its own Vulkan device and owns Present. The default.
 * - DirectX 12: the same on BasicRHI's D3D12 device (CS_ORG_NATIVE_BACKEND=d3d12).
 *
 * Where the mode comes from, first match wins:
 * 1. The switch CS_ORG_NATIVE_BACKEND, set by the user (environment, CommunityShaders.env or the switches file).
 * 2. A test run (CommunityShaders-Test.json): its own switches only (Vulkan when they set none), so the menu choice never
 *    changes what a test runs.
 * 3. The override in the feature's ini (Data\Shaders\Features\GraphicsAPI.ini, [Override] Mode).
 * 4. The menu choice, saved in SettingsUser.json ("Graphics API": { "Mode": ... }).
 * 5. The default (DefaultMode): Vulkan.
 *
 * The ini and the settings file take any capitalization of these names (see FromKey): vulkan or vk; d3d12 or dx12.
 * They may still hold the name of a mode Community Shaders no longer has (IsRemovedKey). That choice counts as none, and the menu
 * says so once.
 *
 * Both modes take "Multithreaded engine" (saved as "Multithreaded", on when missing): on, the render thread, the
 * simulation lane and presentation interpolation; off, lockstep (RenderGraph::Mode::Lockstep), input, update and render in order on
 * the main thread, the compatibility mode. CS_ORG_NATIVE_LOCKSTEP overrides it; a test run without that switch is multithreaded.
 */
struct GraphicsAPI : Feature
{
	enum class Mode : int
	{
		NativeVulkan,
		NativeD3D12,
		Count
	};

	/** @brief What decided the mode this session runs on. */
	enum class Source : int
	{
		Default,
		Menu,
		Ini,
		TestRun,
		Environment,
	};

	static GraphicsAPI* GetSingleton();

	/**
	 * @brief SKSEPlugin_Load, after the test configuration and before native mode's switches: picks the mode (see the struct's
	 * comment) and sets CS_ORG_NATIVE_BACKEND for it. Reads SettingsUser.json itself: State has not loaded yet.
	 */
	static void ApplyAtBoot();

	/** @brief Logs ApplyAtBoot's choice again once SKSE's log is up: SKSE::Init starts the log file over, losing what came before. */
	static void LogBoot();

	/** @brief The mode this session runs on. */
	static Mode BootMode();

	/** @brief Whether this session is multithreaded. */
	static bool BootMultithreaded();

	/** @brief What decided BootMode(). */
	static Source BootSource();

	/** @brief "vulkan" or "d3d12": the spelling the menu saves. */
	static const char* Key(Mode a_mode);

	/** @brief The mode a key names; Mode::Count when it names none. Ignores ASCII case and surrounding whitespace. */
	static Mode FromKey(std::string_view a_key);

	/** @brief Whether a key names a mode that runs the game on Direct3D 11 or DXVK, which settings files may still hold. */
	static bool IsRemovedKey(std::string_view a_key);

	/** @brief Whether this build can run a_mode (D3D12 needs its backend). */
	static bool Available(Mode a_mode);

	std::string GetName() override { return "Graphics API"; }
	std::string GetDisplayName() override;
	std::string GetShortName() override { return "GraphicsAPI"; }
	std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	bool IsCore() const override { return true; }
	bool IsAlwaysEnabled() const override { return true; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override;

	/** @brief Shows the notice about a removed mode (IsRemovedKey) that ApplyAtBoot found, and saves that it was shown. */
	void DataLoaded() override;

	void DrawSettings() override;
	void LoadSettings(json& o_json) override;
	void SaveSettings(json& o_json) override;
	void RestoreDefaultSettings() override;

	/** @brief The mode a start with no choice runs: Vulkan. */
	static Mode DefaultMode();

	// The menu's choices, applied at the next start.
	Mode selected = Mode::NativeVulkan;
	bool multithreaded = true;

	/** @brief The notice about a removed mode in GraphicsAPI.ini was shown. Saved, since the line stays in the file. */
	bool removedModeNoticeShown = false;
};
