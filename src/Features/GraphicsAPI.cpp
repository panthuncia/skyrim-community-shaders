// Graphics API: the menu's choice between Vulkan and DirectX 12, and whether the engine is multithreaded, applied at the next start.

#include "Features/GraphicsAPI.h"

#include "Globals.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Menu/ThemeManager.h"
#include "RenderGraph/Native/D3D12Device.h"
#include "State.h"
#include "Testing/Testing.h"
#include "Utils/FileSystem.h"
#include "Utils/Notifications.h"
#include "Utils/Switches.h"
#include "Utils/UI.h"
#include "Utils/Wine.h"

#include <array>
#include <cstdlib>
#include <imgui.h>

#define I18N_KEY_PREFIX "feature.graphics_api."

namespace
{
	/** @brief What decided the mode this session runs on. */
	enum class Source : int
	{
		Default,
		Menu,
		Ini,
		TestRun,
		Environment,
	};

	struct Boot
	{
		GraphicsAPI::Mode mode = GraphicsAPI::Mode::NativeVulkan;
		GraphicsAPI::Mode asked = GraphicsAPI::Mode::NativeVulkan;  // what source names; mode differs when it cannot run here
		Source source = Source::Default;
		bool multithreaded = true;
		bool threadingSwitched = false;  // CS_ORG_NATIVE_LOCKSTEP was set by the user or a test configuration
	};

	Boot g_boot;
	// Why the chosen DirectX 12 runs on Vulkan this session, or empty.
	std::string g_d3d12Fallback;
	// The chosen DirectX 12 runs on Vulkan because the host is Linux.
	bool g_d3d12OnLinux = false;
	// DirectX 12 runs on the Agility SDK CS ships, not the system's runtime.
	bool g_d3d12Agility = false;
	// The removed mode the settings file or the ini names, until its notice is shown. Empty for none.
	std::string g_removedMode;

	/** @brief The mode the switches ask for, or Mode::Count when CS_ORG_NATIVE_BACKEND is not set. Mode::Resolve rejects other values. */
	GraphicsAPI::Mode FromSwitches()
	{
		if (Switches::Value("CS_ORG_NATIVE_BACKEND").empty())
			return GraphicsAPI::Mode::Count;
		return Switches::EqualsNoCase("CS_ORG_NATIVE_BACKEND", "d3d12") ? GraphicsAPI::Mode::NativeD3D12 : GraphicsAPI::Mode::NativeVulkan;
	}

	/** @brief a_key without the whitespace around it. */
	std::string_view Trimmed(std::string_view a_key)
	{
		constexpr std::string_view kSpace = " \t\r\n";
		const auto first = a_key.find_first_not_of(kSpace);
		return first == std::string_view::npos ? std::string_view{} : a_key.substr(first, a_key.find_last_not_of(kSpace) - first + 1);
	}

	bool SameKey(std::string_view a_left, std::string_view a_right)
	{
		return a_left.size() == a_right.size() && _strnicmp(a_left.data(), a_right.data(), a_left.size()) == 0;
	}

	/** @brief "vulkan" or "d3d12": the spelling the menu saves. */
	const char* KeyOf(GraphicsAPI::Mode a_mode)
	{
		return a_mode == GraphicsAPI::Mode::NativeD3D12 ? "d3d12" : "vulkan";
	}

	/** @brief The mode a key names; Mode::Count when it names none. Ignores ASCII case and surrounding whitespace. */
	GraphicsAPI::Mode FromKey(std::string_view a_key)
	{
		a_key = Trimmed(a_key);
		if (SameKey(a_key, "vulkan") || SameKey(a_key, "vk"))
			return GraphicsAPI::Mode::NativeVulkan;
		if (SameKey(a_key, "d3d12") || SameKey(a_key, "dx12"))
			return GraphicsAPI::Mode::NativeD3D12;
		return GraphicsAPI::Mode::Count;
	}

	/** @brief Whether a key names a mode that runs the game on Direct3D 11 or DXVK, which settings files may still hold. */
	bool IsRemovedKey(std::string_view a_key)
	{
		static constexpr std::string_view kRemoved[] = { "dxvk", "guest", "legacy-compat", "d3d11", "dx11" };
		a_key = Trimmed(a_key);
		return std::ranges::any_of(kRemoved, [&](std::string_view a_removed) { return SameKey(a_key, a_removed); });
	}

	/** @brief Whether this build can run a_mode (D3D12 needs its backend). */
	bool Available(GraphicsAPI::Mode a_mode)
	{
#if defined(CS_ORG_HAS_D3D12)
		(void)a_mode;
		return true;
#else
		return a_mode == GraphicsAPI::Mode::NativeVulkan;
#endif
	}

	/** @brief The ini override ([Override] Mode), or Mode::Count when the ini sets none. A removed mode's name goes to a_removed. */
	GraphicsAPI::Mode FromIni(std::string& a_removed)
	{
		const auto path = Util::PathHelpers::GetFeatureIniPath("GraphicsAPI");
		CSimpleIniA ini;
		ini.SetUnicode();
		if (ini.LoadFile(path.c_str()) < 0)
			return GraphicsAPI::Mode::Count;
		const char* value = ini.GetValue("Override", "Mode", "");
		if (!value || !*value)
			return GraphicsAPI::Mode::Count;
		const auto mode = FromKey(value);
		if (IsRemovedKey(value)) {
			a_removed = Trimmed(value);
			logger::warn("[Graphics API] {}: [Override] Mode = {} is a removed mode; ignored", path.filename().string(), value);
		} else if (mode == GraphicsAPI::Mode::Count) {
			logger::error("[Graphics API] {}: [Override] Mode = {} is not a mode (vulkan or d3d12); ignored", path.filename().string(), value);
		}
		return mode;
	}

	/** @brief The menu's saved choices, read from SettingsUser.json. */
	struct Saved
	{
		GraphicsAPI::Mode mode = GraphicsAPI::Mode::Count;  // Count when the file holds none
		bool multithreaded = true;                          // on when the file holds none
		std::string removed;                                // the removed mode the file names, or empty
		bool removedModeNoticeShown = false;
	};

	Saved FromSettings()
	{
		Saved saved;
		const auto settings = Util::FileHelpers::ReadJsonObject(Util::PathHelpers::GetSettingsUserPath(), "user config (Graphics API)");
		if (!settings)
			return saved;
		const auto feature = settings->find("Graphics API");
		if (feature == settings->end() || !feature->is_object())
			return saved;
		if (const auto mode = feature->find("Mode"); mode != feature->end() && mode->is_string()) {
			const auto key = mode->get<std::string>();
			saved.mode = FromKey(key);
			if (IsRemovedKey(key)) {
				saved.removed = Trimmed(key);
				logger::warn("[Graphics API] the saved mode {} is a removed mode; ignored", saved.removed);
			}
		}
		if (const auto shown = feature->find("RemovedModeNoticeShown"); shown != feature->end() && shown->is_boolean())
			saved.removedModeNoticeShown = shown->get<bool>();
		if (const auto threads = feature->find("Multithreaded"); threads != feature->end() && threads->is_boolean())
			saved.multithreaded = threads->get<bool>();
		return saved;
	}

	/**
	 * @brief Writes the menu's choice into SettingsUser.json now, leaving every other entry as it is. The choice only matters at the
	 * next start, so it must not wait for the menu's Save button: a restart right away would lose it.
	 * Every choice is written, the default's too, so a later change of the default does not move a user who chose a mode.
	 */
	bool SaveChoice(GraphicsAPI::Mode a_mode, bool a_multithreaded, bool a_removedModeNoticeShown)
	{
		const auto path = Util::PathHelpers::GetSettingsUserPath();
		json settings = json::object();
		std::error_code error;
		if (std::filesystem::exists(path, error)) {
			auto loaded = Util::FileHelpers::ReadJsonObject(path, "user config (Graphics API)");
			if (!loaded) {
				// Rewriting an unreadable file would lose the user's other settings.
				logger::error("[Graphics API] {} could not be read, so the choice of {} was not saved", path.string(), KeyOf(a_mode));
				return false;
			}
			settings = std::move(*loaded);
		}
		auto& feature = settings["Graphics API"];
		if (!feature.is_object())
			feature = json::object();
		feature["Mode"] = KeyOf(a_mode);
		feature["Multithreaded"] = a_multithreaded;
		if (a_removedModeNoticeShown)
			feature["RemovedModeNoticeShown"] = true;
		if (!Util::FileHelpers::WriteJsonAtomically(path, settings, 1, "config (Graphics API)"))
			return false;
		logger::info("[Graphics API] Saved {} ({}) for the next start in {}", KeyOf(a_mode), a_multithreaded ? "multithreaded" : "lockstep",
			path.string());
		return true;
	}

	const char* SourceName(Source a_source)
	{
		switch (a_source) {
		case Source::Menu:
			return "the menu";
		case Source::Ini:
			return "GraphicsAPI.ini";
		case Source::TestRun:
			return "the test run";
		case Source::Environment:
			return "the switches";
		default:
			return "the default";
		}
	}

	const char* ModeName(GraphicsAPI::Mode a_mode)
	{
		return a_mode == GraphicsAPI::Mode::NativeD3D12 ? "Native D3D12" : "Native Vulkan";
	}

	/** @brief The mode as the menu names it. */
	const char* ModeLabel(GraphicsAPI::Mode a_mode)
	{
		return a_mode == GraphicsAPI::Mode::NativeD3D12 ? T(TKEY("mode_d3d12"), "DirectX 12") : T(TKEY("mode_vulkan"), "Vulkan");
	}
}

GraphicsAPI* GraphicsAPI::GetSingleton()
{
	return &globals::features::graphicsAPI;
}

namespace
{
	/**
	 * @brief Lockstep for a_boot: CS_ORG_NATIVE_LOCKSTEP when set, else a_saved, which holds the menu's choice.
	 * In lockstep it sets the switch (RenderGraph::Mode reads it) and turns the simulation lane off unless CS_SIM_LANE is set.
	 */
	void ApplyThreading(Boot& a_boot, const Saved& a_saved)
	{
		a_boot.threadingSwitched = Switches::IsSet("CS_ORG_NATIVE_LOCKSTEP");
		if (a_boot.threadingSwitched)
			a_boot.multithreaded = !Switches::On("CS_ORG_NATIVE_LOCKSTEP");
		else
			a_boot.multithreaded = a_saved.multithreaded;
		if (a_boot.multithreaded)
			return;
		Switches::Set("CS_ORG_NATIVE_LOCKSTEP", "1");
		// The lane steps the world beside the main thread's updates; lockstep runs the engine's own order.
		if (!Switches::IsSet("CS_SIM_LANE"))
			Switches::Set("CS_SIM_LANE", "off");
		else
			logger::info("[Graphics API] lockstep with CS_SIM_LANE={} as set", Switches::Value("CS_SIM_LANE"));
		logger::info("[Graphics API] multithreaded engine off: input, update and render in order on the main thread");
	}
}

namespace
{
	/**
	 * @brief A DirectX 12 choice runs on Vulkan on Linux (Util::Wine::OnLinux), and when neither the system's D3D12 runtime nor the Agility SDK CS ships can make
	 * the device it needs (RenderGraph::Engine::ResolveD3D12Runtime). Vulkan draws the same frames, so the game starts instead of
	 * failing. CS_ORG_D3D12_SDK forces a runtime for tests, so with it set the device creation reports the failure instead.
	 * @return True when the mode changed to Vulkan.
	 */
	bool FallBackFromD3D12(GraphicsAPI::Mode& a_mode, Source a_source)
	{
		if (a_mode != GraphicsAPI::Mode::NativeD3D12)
			return false;
		std::string reason;
		if (Util::Wine::OnLinux()) {
			g_d3d12OnLinux = true;
			reason = "it is not available on Linux";
		} else if (Switches::IsSet("CS_ORG_D3D12_SDK") || RenderGraph::Engine::ResolveD3D12Runtime(reason, g_d3d12Agility)) {
			return false;
		}
		logger::warn("[Graphics API] DirectX 12 (set by {}) cannot run here: {}. Running on Native Vulkan", SourceName(a_source), reason);
		g_d3d12Fallback = std::move(reason);
		a_mode = GraphicsAPI::Mode::NativeVulkan;
		return true;
	}
}

void GraphicsAPI::ApplyAtBoot()
{
	Boot boot;
	const bool testRun = Testing::Configured();
	const Saved saved = testRun ? Saved{} : FromSettings();
	std::string removed;
	const auto ini = testRun ? Mode::Count : FromIni(removed);
	// The settings file's name goes with the next save. The ini's line stays, so its notice is remembered.
	if (!saved.removed.empty())
		g_removedMode = saved.removed;
	else if (!saved.removedModeNoticeShown)
		g_removedMode = removed;
	if (const auto mode = FromSwitches(); mode != Mode::Count) {
		// Set by the user or a test configuration: left as it is, but for DirectX 12 where it cannot run.
		boot.mode = boot.asked = mode;
		boot.source = Source::Environment;
		if (FallBackFromD3D12(boot.mode, boot.source))
			Switches::Set("CS_ORG_NATIVE_BACKEND", "vulkan");
		ApplyThreading(boot, saved);
		g_boot = boot;
		logger::info("[Graphics API] {} (set by the switches: CS_ORG_NATIVE_BACKEND={})", ModeName(boot.mode), Switches::Value("CS_ORG_NATIVE_BACKEND"));
		return;
	}
	if (testRun) {
		boot.source = Source::TestRun;
	} else if (ini != Mode::Count) {
		boot.mode = ini;
		boot.source = Source::Ini;
	} else if (saved.mode != Mode::Count) {
		boot.mode = saved.mode;
		boot.source = Source::Menu;
	}
	boot.asked = boot.mode;
	if (!Available(boot.mode)) {
		logger::error("[Graphics API] {} (set by {}) is not in this build; running on Native Vulkan", ModeName(boot.mode), SourceName(boot.source));
		boot.mode = Mode::NativeVulkan;
	}
	FallBackFromD3D12(boot.mode, boot.source);
	Switches::Set("CS_ORG_NATIVE_BACKEND", KeyOf(boot.mode));
	ApplyThreading(boot, saved);
	g_boot = boot;
	logger::info("[Graphics API] {} (set by {})", ModeName(boot.mode), SourceName(boot.source));
}

void GraphicsAPI::LogBoot()
{
	logger::info("[Graphics API] {} (set by {})", ModeName(g_boot.mode), SourceName(g_boot.source));
	if (!g_removedMode.empty())
		logger::info("[Graphics API] the mode {} is removed; the menu says so once", g_removedMode);
	if (!g_d3d12Fallback.empty())
		logger::warn("[Graphics API] DirectX 12 cannot run here: {}. Running on Native Vulkan", g_d3d12Fallback);
	else if (g_d3d12Agility)
		logger::info("[Graphics API] DirectX 12 runs on the Agility SDK Community Shaders ships");
}

GraphicsAPI::Mode GraphicsAPI::BootMode()
{
	return g_boot.mode;
}

std::string GraphicsAPI::GetDisplayName()
{
	return T(TKEY("name"), "Graphics API");
}

std::pair<std::string, std::vector<std::string>> GraphicsAPI::GetFeatureSummary()
{
	return { T(TKEY("description"), "Chooses the graphics API Community Shaders runs the game on. Takes effect after a restart."),
		{ T(TKEY("key_feature_vulkan"), "Vulkan: Community Shaders draws the game on its own Vulkan device (default)"),
			T(TKEY("key_feature_d3d12"), "DirectX 12: the same on a DirectX 12 device"),
			T(TKEY("key_feature_multithreaded"), "Multithreaded engine: rendering on its own thread; off runs everything in the game's own order, for compatibility") } };
}

void GraphicsAPI::DataLoaded()
{
	if (g_removedMode.empty())
		return;
	Util::Notifications::Show(I18n::GetSingleton()->Format(TKEY("removed_mode"), { { "mode", g_removedMode }, { "api", ModeLabel(BootMode()) } },
								  "Community Shaders no longer has the graphics API you chose ({mode}), so the game runs on {api}. You can change it on the "
								  "Graphics API page. If another mod misbehaves, turn Multithreaded engine off there."),
		Util::Colors::GetWarning(), ThemeManager::Constants::REMOVED_MODE_TOAST_SECONDS);
	logger::info("[Graphics API] told the user that the mode {} is removed", g_removedMode);
	g_removedMode.clear();
	removedModeNoticeShown = true;
	SaveChoice(selected, multithreaded, removedModeNoticeShown);
}

void GraphicsAPI::DrawSettings()
{
	const auto& theme = Menu::GetSingleton()->GetTheme();
	const std::array<const char*, static_cast<size_t>(Mode::Count)> tooltips = {
		T(TKEY("mode_vulkan_tooltip"), "Community Shaders makes its own Vulkan device and draws the game through its render graph. The default."),
		T(TKEY("mode_d3d12_tooltip"), "As Vulkan, on a DirectX 12 device. Some features are not available yet."),
	};

	const auto boot = BootMode();
	const auto source = g_boot.source;
	if (!g_boot.multithreaded)
		ImGui::Text("%s %s, %s", T(TKEY("running_on"), "Running on:"), ModeLabel(boot), T(TKEY("running_lockstep"), "lockstep"));
	else
		ImGui::Text("%s %s", T(TKEY("running_on"), "Running on:"), ModeLabel(boot));

	const bool overridden = source == Source::Environment || source == Source::Ini || source == Source::TestRun;
	if (g_d3d12OnLinux) {
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			T(TKEY("d3d12_linux_fallback"), "DirectX 12 was chosen, but it is not available on Linux, so the game runs on Vulkan."));
		ImGui::PopTextWrapPos();
	} else if (!g_d3d12Fallback.empty()) {
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			I18n::GetSingleton()->Format(TKEY("d3d12_fallback"), { { "reason", g_d3d12Fallback } },
									"DirectX 12 was chosen, but it cannot run on this system ({reason}), so the game runs on Vulkan. DirectX 12 needs Windows 11, "
									"or Windows 10 22H2 with its updates from September 2023 or later.")
				.c_str());
		ImGui::PopTextWrapPos();
	} else if (g_d3d12Agility && boot == Mode::NativeD3D12) {
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(T(TKEY("d3d12_agility"),
			"This version of Windows has an older DirectX 12, so the game runs on the DirectX 12 Agility SDK that Community Shaders "
			"includes."));
		ImGui::PopTextWrapPos();
	}
	ImGui::Spacing();
	ImGui::TextUnformatted(T(TKEY("next_start"), "At the next start:"));
	for (const auto mode : { Mode::NativeVulkan, Mode::NativeD3D12 }) {
		const auto i = static_cast<size_t>(mode);
		const bool notOnLinux = mode == Mode::NativeD3D12 && Util::Wine::OnLinux();
		Util::DisableGuard disable(!Available(mode) || notOnLinux);
		if (ImGui::RadioButton(ModeLabel(mode), selected == mode) && selected != mode) {
			selected = mode;
			SaveChoice(selected, multithreaded, removedModeNoticeShown);
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(tooltips[i]);
			if (notOnLinux)
				ImGui::TextUnformatted(T(TKEY("not_on_linux"), "Not available on Linux: DirectX 12 would be translated to Vulkan there. Use Vulkan."));
			else if (!Available(mode))
				ImGui::TextUnformatted(T(TKEY("not_built"), "This build does not include this mode."));
		}
	}
	if (ImGui::Checkbox(T(TKEY("multithreaded"), "Multithreaded engine"), &multithreaded))
		SaveChoice(selected, multithreaded, removedModeNoticeShown);
	Util::SettingHint(T(TKEY("multithreaded_tooltip"),
		"On: Community Shaders renders on its own thread while the game updates, and non-player characters can step at their own rate. "
		"Off: input, the game's update and rendering run one after the other on the game's main thread, as the game does without "
		"Community Shaders. Turn it off when another mod misbehaves."));

	ImGui::Spacing();
	if (overridden) {
		const char* why = source == Source::Ini ?
		                      T(TKEY("override_ini"), "GraphicsAPI.ini ([Override] Mode) sets the mode, so this choice applies only once that line is removed.") :
		                  source == Source::TestRun ?
		                      T(TKEY("override_test"), "This is a test run: its configuration sets the mode, and this choice applies to normal starts.") :
		                      T(TKEY("override_env"), "The switch CS_ORG_NATIVE_BACKEND sets the mode, so this choice applies only once that switch is unset.");
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(theme.StatusPalette.Warning, "%s", why);
		ImGui::PopTextWrapPos();
	} else if (selected != boot && selected != g_boot.asked) {
		// A choice that cannot run here was asked for at this start too, so another start changes nothing.
		ImGui::TextColored(theme.StatusPalette.RestartNeeded, "%s", T(TKEY("restart"), "Restart the game to switch the graphics API."));
	}
	if (g_boot.threadingSwitched) {
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			T(TKEY("threading_override_env"), "The switch CS_ORG_NATIVE_LOCKSTEP sets the threading, so \"Multithreaded engine\" applies only once that switch is unset."));
		ImGui::PopTextWrapPos();
	} else if (multithreaded != g_boot.multithreaded && source != Source::TestRun) {
		ImGui::TextColored(theme.StatusPalette.RestartNeeded, "%s", T(TKEY("threading_restart"), "Restart the game to switch the multithreaded engine."));
	}
}

void GraphicsAPI::LoadSettings(json& o_json)
{
	selected = Mode::NativeVulkan;
	multithreaded = true;
	if (const auto found = o_json.find("Mode"); found != o_json.end() && found->is_string()) {
		const auto mode = FromKey(found->get<std::string>());
		if (mode != Mode::Count)
			selected = mode;
	}
	if (const auto found = o_json.find("Multithreaded"); found != o_json.end() && found->is_boolean())
		multithreaded = found->get<bool>();
	if (const auto found = o_json.find("RemovedModeNoticeShown"); found != o_json.end() && found->is_boolean())
		removedModeNoticeShown = found->get<bool>();
}

void GraphicsAPI::SaveSettings(json& o_json)
{
	o_json["Mode"] = KeyOf(selected);
	o_json["Multithreaded"] = multithreaded;
	if (removedModeNoticeShown)
		o_json["RemovedModeNoticeShown"] = true;
}

void GraphicsAPI::RestoreDefaultSettings()
{
	selected = Mode::NativeVulkan;
	multithreaded = true;
}
