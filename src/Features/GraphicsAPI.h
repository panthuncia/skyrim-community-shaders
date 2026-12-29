#pragma once

#include "Feature.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * @brief Which API Community Shaders runs the game on, from the next start: Vulkan (the default), or Direct3D 12, which is not
 * available on Linux.
 *
 * The first of these decides:
 * 1. The switch CS_ORG_NATIVE_BACKEND, set by the user.
 * 2. A test run: Vulkan, so that the menu choice never changes what a test runs.
 * 3. The override in GraphicsAPI.ini ([Override] Mode).
 * 4. The menu choice in SettingsUser.json. Both files take vulkan, vk, d3d12 or dx12. The name of a mode that no longer exists counts
 *    as no choice, and the menu says so once.
 *
 * "Multithreaded engine" off is the compatibility mode: input, update and render run in order on the main thread
 * (RenderGraph::Mode::Lockstep). CS_ORG_NATIVE_LOCKSTEP overrides it, and a test run ignores the setting.
 */
struct GraphicsAPI : Feature
{
	enum class Mode : int
	{
		NativeVulkan,
		NativeD3D12,
		Count
	};

	static GraphicsAPI* GetSingleton();

	/** @brief In SKSEPlugin_Load, before the renderer reads its switches. Reads SettingsUser.json itself, since State has not loaded yet. */
	static void ApplyAtBoot();

	/** @brief Logs ApplyAtBoot's choice again, since SKSE::Init starts the log file over. */
	static void LogBoot();

	/** @brief This session's mode. */
	static Mode BootMode();

	std::string GetName() override { return "Graphics API"; }
	std::string GetDisplayName() override;
	std::string GetShortName() override { return "GraphicsAPI"; }
	std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	bool IsCore() const override { return true; }
	bool IsAlwaysEnabled() const override { return true; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override;

	/** @brief Shows the notice about a removed mode once. */
	void DataLoaded() override;

	void DrawSettings() override;
	void LoadSettings(json& o_json) override;
	void SaveSettings(json& o_json) override;
	void RestoreDefaultSettings() override;

	// Applied at the next start.
	Mode selected = Mode::NativeVulkan;
	bool multithreaded = true;

	/** @brief Saved, since the removed mode's line stays in GraphicsAPI.ini. */
	bool removedModeNoticeShown = false;
};
