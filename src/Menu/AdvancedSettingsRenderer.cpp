#include "AdvancedSettingsRenderer.h"
#include "CSEditor/Browser/BrowserWidgets.h"
#include "Snapshot/EngineReads.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <memory>

#include "CSEditor/EditorWindow.h"
#include "Diagnostics/Memory/AddressSpace.h"
#include "FeatureIssues.h"
#include "Features/CameraLatencyFix.h"
#include "Features/PerformanceOverlay/ABTesting/ABTesting.h"
#include "Fonts.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Menu/Icons/helpers/IconFonts.h"
#include "Menu/MenuIcons.h"
#include "Menu/TextureViewer.h"
#include "RenderGraph/Mode.h"
#include "ShaderCache.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Step.h"
#include "Snapshot/PresentationClock.h"
#include "State.h"
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/Format.h"
#include "Utils/GameThread.h"
#include "Utils/MenuState.h"
#include "Utils/Switches.h"
#include "Utils/UI.h"
#include "Vram/VramLedger.h"

#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Async/LatestSlot.h"
#include "RenderGraph/MemoryWindow.h"

namespace
{
	namespace Ids = SettingsSectionIds;

	// Setting labels the Settings page search matches, per section; keep in step with the widgets below
	constexpr SettingsSearchEntry kSearchIndex[] = {
		// Shaders & Cache (compiler controls)
		{ Ids::kShadersCache, "menu.advanced.dump_shaders", "Dump Shaders" },
		{ Ids::kShadersCache, "menu.advanced.clear_shader_cache", "Clear Shader Cache" },
		// Developer
		{ Ids::kDeveloper, "menu.advanced.enable_developer_mode", "Enable Developer Mode" },
		{ Ids::kDeveloper, "menu.advanced.enable_file_watcher", "Enable File Watcher" },
		{ Ids::kDeveloper, "menu.advanced.dump_feature_defaults", "Dump All Feature Defaults to JSON" },
		{ Ids::kDeveloper, "menu.advanced.statistics", "Statistics" },
		{ Ids::kDeveloper, "menu.advanced.frame_annotations", "Frame Annotations" },
		{ Ids::kDeveloper, "menu.advanced.shader_store_limit", "Shader Store Size Limit" },
		// Logging
		{ Ids::kLogging, "menu.advanced.log_level", "Log Level" },
		{ Ids::kLogging, "menu.advanced.shader_defines", "Shader Defines" },
		{ Ids::kLogging, "menu.advanced.dump_ini_settings", "Dump Ini Settings" },
		{ Ids::kLogging, "menu.advanced.open_logs", "Open Logs" },
		// Shader Debug
		{ Ids::kShaderDebug, "menu.advanced.texture_viewer", "Texture Viewer" },
		// Simulation
		{ Ids::kSimulation, "menu.advanced.simulation_decoupled", "Decouple NPC Simulation" },
		{ Ids::kSimulation, "menu.advanced.simulation_rate", "NPC Simulation Rate" },
		{ Ids::kSimulation, "menu.advanced.motion_interpolation", "Motion Interpolation" },
		// Testing (the A/B testing label is not translated)
		{ Ids::kTesting, nullptr, "A/B Test Interval" },
		{ Ids::kTesting, "menu.advanced.test_conditions", "Test Conditions" },
		// Disable at Boot
		{ Ids::kDisableAtBoot, "menu.settings.disabled_only", "Disabled only" },
	};

	constexpr double kStoreUsageRefreshSeconds = 5.0;
	constexpr double kBytesPerMB = 1024.0 * 1024.0;

	/// Location and size of the shader store and the pipeline caches beside it, with the store's size limit.
	void DrawShaderStoreDetails(SIE::ShaderCache* a_cache)
	{
		// Measuring walks the whole store, so it runs on the blocking lane every few seconds instead of in the frame.
		static SIE::ShaderCache::ShaderStoreUsage usage;
		static RenderGraph::Frame::LatestSlot<SIE::ShaderCache::ShaderStoreUsage, RenderGraph::Frame::WholeValue> measured;
		static std::atomic<bool> measuring{ false };
		static double lastRefresh = -kStoreUsageRefreshSeconds;
		const double now = ImGui::GetTime();
		(void)measured.TakeInto(usage);
		if (now - lastRefresh >= kStoreUsageRefreshSeconds && !measuring.exchange(true)) {
			const auto measure = [a_cache] {
				measured.Post(std::make_unique<SIE::ShaderCache::ShaderStoreUsage>(a_cache->GetShaderStoreUsage()));
				measuring = false;
			};
			if (!RenderGraph::Frame::Detach(RenderGraph::Frame::Executor::Streaming, "shader store usage", measure))
				measuring = false;
			lastRefresh = now;
		}

		ImGui::SeparatorText(T("menu.advanced.shader_store", "Shader Store"));
		ImGui::TextDisabled("%s", I18n::GetSingleton()->Format("menu.advanced.shader_store_location", { { "path", usage.path } }, "Location: {path}").c_str());
		ImGui::TextDisabled("%s", I18n::GetSingleton()->Format("menu.advanced.shader_store_usage",
														  { { "count", std::to_string(usage.artifacts) },
															  { "size", std::format("{:.0f}", static_cast<double>(usage.bytes) / kBytesPerMB) },
															  { "cap", std::format("{:.0f}", static_cast<double>(usage.maxBytes) / kBytesPerMB) } },
														  "Stored: {count} shaders, {size} MB (limit {cap} MB)")
									  .c_str());
		ImGui::TextDisabled("%s", I18n::GetSingleton()->Format("menu.advanced.pipeline_cache_usage",
														  { { "count", std::to_string(usage.pipelineFiles) },
															  { "size", std::format("{:.0f}", static_cast<double>(usage.pipelineBytes) / kBytesPerMB) } },
														  "Graphics driver pipeline caches: {count} files, {size} MB")
									  .c_str());
		Util::HoverTip(T("menu.advanced.pipeline_cache_usage_tooltip",
			"Pipelines the graphics driver has already compiled, for each graphics card and setup this game ran with. "
			"Files that were not used for a month of play are deleted by themselves. Clear Shader Cache deletes all of them."));

		auto limitMB = static_cast<int>(globals::state->shaderStoreMaxMB.load(std::memory_order_relaxed));
		if (ImGui::SliderInt(T("menu.advanced.shader_store_limit", "Shader Store Size Limit"), &limitMB,
				static_cast<int>(State::kShaderStoreMinMB), static_cast<int>(State::kShaderStoreMaxMB), "%d MB", ImGuiSliderFlags_AlwaysClamp))
			globals::state->shaderStoreMaxMB.store(static_cast<uint32_t>(limitMB), std::memory_order_relaxed);
		Util::HoverTip(T("menu.advanced.shader_store_limit_tooltip",
			"Applies at the next start. Shaders that no setup uses any more are deleted first, then the longest unused. "
			"Shaders used in the last few starts are always kept, even over this limit. "
			"Keep several builds' worth if you switch branches or feature sets."));
	}
}

std::span<const SettingsSearchEntry> AdvancedSettingsRenderer::GetSearchIndex()
{
	return kSearchIndex;
}

void AdvancedSettingsRenderer::RenderCompilerSection()
{
	auto shaderCache = globals::shaderCache;
	Util::SectionCard card("##ShaderCompiler", ICON_TI_SETTINGS, T("menu.settings.section_compiler", "Compiler"));

	bool useDump = shaderCache->IsDump();
	if (ImGui::Checkbox(T("menu.advanced.dump_shaders", "Dump Shaders"), &useDump)) {
		shaderCache->SetDump(useDump);
	}
	Util::SettingHint(T("menu.advanced.dump_shaders_tooltip", "Dump shaders at startup. This should be used only when reversing shaders. Normal users don't need this."));
}

void AdvancedSettingsRenderer::RenderSimulationSection()
{
	Util::SectionCard card("##Simulation", ICON_TI_SETTINGS, T("menu.advanced.simulation", "Simulation Lane"));
	{
		// Lockstep (Graphics API's Multithreaded engine off) runs the engine's own order whatever the setting says.
		const bool lockstep = RenderGraph::Mode::Lockstep();
		const Util::DisableGuard disable(lockstep);
		bool decoupled = Simulation::Setting() == Simulation::Variant::Lane;
		if (ImGui::Checkbox(T("menu.advanced.simulation_decoupled", "Decouple NPC Simulation"), &decoupled))
			Simulation::SetSetting(decoupled ? Simulation::Variant::Lane : Simulation::Variant::EngineUpdate);
		Util::SettingHint(T("menu.advanced.simulation_decoupled_hint",
			"Steps non-player characters, physics, scripts and the world at the rate below, while your character, the camera, input and "
			"menus update as fast as the game runs. Many animating characters then no longer slow down your own updates. "
			"Turn it off to step everything together, as the game does without Community Shaders. A change takes a restart."));
		if (lockstep)
			Util::SettingHint(T("menu.advanced.simulation_lockstep_hint", "Off while Multithreaded engine is off (Graphics API)."));
	}
	{
		const Util::DisableGuard disable(Simulation::Running() != Simulation::Variant::Lane);
		auto rate = static_cast<int>(Simulation::Lane::GetRate());
		if (ImGui::SliderInt(T("menu.advanced.simulation_rate", "NPC Simulation Rate"), &rate, static_cast<int>(Simulation::Lane::kRateMin),
				static_cast<int>(Simulation::Lane::kRateMax), "%d Hz", ImGuiSliderFlags_AlwaysClamp))
			Simulation::Lane::SetRate(static_cast<std::uint32_t>(rate));
		Util::SettingHint(T("menu.advanced.simulation_rate_hint",
			"How many times a second non-player characters and the world are stepped when decoupled. Higher is smoother and costs more."));
	}

	namespace Presentation = Snapshot::PresentationClock;
	const bool available = Presentation::Available();
	{
		const Util::DisableGuard disable(!available || Presentation::Overridden());
		bool interpolate = Presentation::Overridden() ? Presentation::Effective() : Presentation::Setting();
		if (ImGui::Checkbox(T("menu.advanced.motion_interpolation", "Motion Interpolation"), &interpolate))
			Presentation::SetSetting(interpolate);
		Util::SettingHint(T("menu.advanced.motion_interpolation_hint",
			"Moves things smoothly between game updates: each frame shows the camera, your character, other "
			"characters, physics objects, lights, grass bending and scrolling textures blended between their last two updates, instead "
			"of jumping at each update. The cost is a small delay: your character and the camera's position are shown one game update "
			"late, and other characters and physics one NPC simulation step late. Mouse and gamepad look stay immediate."));
	}
	if (!available)
		ImGui::TextDisabled("%s", T("menu.advanced.simulation_lockstep_hint", "Off while Multithreaded engine is off (Graphics API)."));
	else if (Presentation::Overridden())
		ImGui::TextDisabled("%s", T("menu.advanced.motion_interpolation_overridden", "Set by CS_MOTION_INTERP for this session."));

	if (Util::DebugSection section; section) {
		if (!available)
			return;
		ImGui::Text(T("menu.advanced.motion_debug_state", "Blending now: %s, clock resets: %llu"),
			Presentation::Active() ? T("menu.advanced.motion_debug_yes", "yes") : T("menu.advanced.motion_debug_no", "no (off, paused, a menu or a cut)"),
			static_cast<unsigned long long>(Presentation::Resets()));
		const auto drawClock = [](const char* a_format, Presentation::Clock a_clock) {
			const auto stats = Presentation::GetStats(a_clock);
			ImGui::Text(a_format, stats.periodMs, stats.delayMs, stats.marginMs, stats.alpha, static_cast<unsigned long long>(stats.samples),
				static_cast<unsigned long long>(stats.anchors), static_cast<unsigned long long>(stats.lateRenders));
		};
		drawClock(T("menu.advanced.motion_debug_main_clock",
					  "Player and camera clock: period %.2f ms, delay %.2f ms, margin %.2f ms, alpha %.2f; %llu samples, %llu anchors, %llu late renders"),
			Presentation::Clock::Main);
		drawClock(T("menu.advanced.motion_debug_lane_clock",
					  "NPC and physics clock: period %.2f ms, delay %.2f ms, margin %.2f ms, alpha %.2f; %llu samples, %llu anchors, %llu late renders"),
			Presentation::Clock::Lane);
		const auto held = [](Presentation::Held a_kind) { return static_cast<unsigned long long>(Presentation::HeldCount(a_kind)); };
		ImGui::Text(T("menu.advanced.motion_debug_held", "Blending: rows %llu, palette blocks %llu, lights %llu, grass bodies %llu, texture transforms %llu"),
			held(Presentation::Held::Rows), held(Presentation::Held::Palettes), held(Presentation::Held::Lights), held(Presentation::Held::Grass),
			held(Presentation::Held::TextureTransforms));
		ImGui::TextDisabled("%s", T("menu.advanced.motion_debug_input_hint", "The mouse and gamepad source is in Camera Latency Fix's Debug section."));
	}
}

void AdvancedSettingsRenderer::RenderLoggingSection()
{
	auto shaderCache = globals::shaderCache;

	// Log Level selection
	spdlog::level::level_enum logLevel = globals::state->GetLogLevel();
	// In spdlog level order; each entry explains what that level writes
	const std::pair<const char*, const char*> levels[] = {
		{ T("menu.advanced.log_level_trace", "Trace"), T("menu.advanced.log_level_trace_tooltip", "Everything, down to per-frame detail. Logs grow quickly and the game may slow down. Also turns on Developer Mode.") },
		{ T("menu.advanced.log_level_debug", "Debug"), T("menu.advanced.log_level_debug_tooltip", "Extra detail for tracking down a problem. Also turns on Developer Mode.") },
		{ T("menu.advanced.log_level_info", "Info"), T("menu.advanced.log_level_info_tooltip", "Normal startup and status messages, plus everything below. The default.") },
		{ T("menu.advanced.log_level_warn", "Warn"), T("menu.advanced.log_level_warn_tooltip", "Problems Community Shaders worked around, plus errors.") },
		{ T("menu.advanced.log_level_err", "Error"), T("menu.advanced.log_level_err_tooltip", "Only failures, such as a shader that did not compile.") },
		{ T("menu.advanced.log_level_critical", "Critical"), T("menu.advanced.log_level_critical_tooltip", "Only failures that stop Community Shaders from working.") },
		{ T("menu.advanced.log_level_off", "Off"), T("menu.advanced.log_level_off_tooltip", "Nothing is written to the log.") },
	};
	const int currentLevel = std::clamp(static_cast<int>(logLevel), 0, static_cast<int>(std::size(levels)) - 1);
	if (ImGui::BeginCombo(T("menu.advanced.log_level", "Log Level"), levels[currentLevel].first)) {
		for (int i = 0; i < static_cast<int>(std::size(levels)); ++i) {
			const bool selected = i == currentLevel;
			if (Util::Selectable(levels[i].first, selected))
				globals::state->SetLogLevel(static_cast<spdlog::level::level_enum>(i));
			Util::HoverTip(levels[i].second);
			if (selected)
				ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	Util::HoverTip(T("menu.advanced.log_level_tooltip", "Log level. Trace is most verbose. Default is info. Debug and Trace also enable Developer Mode."));

	// Shader Defines input
	// SetDefines normalizes the string, so the buffer is only reloaded while the input is idle.
	static std::string shaderDefines;
	static bool editingDefines = false;
	if (!editingDefines)
		shaderDefines = globals::state->GetDefinesString();
	ImGui::InputText(T("menu.advanced.shader_defines", "Shader Defines"), &shaderDefines);
	editingDefines = ImGui::IsItemActive();
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		globals::state->SetDefines(shaderDefines);
		shaderCache->Clear();
	}
	Util::HoverTip(T("menu.advanced.shader_defines_tooltip", "Defines for Shader Compiler. Semicolon \";\" separated. Clear with space. Rebuild shaders after making change. Compute Shaders require a restart to recompile."));

	ImGui::Spacing();

	if (Util::LabeledButton("##DumpIni", Icons::TI(ICON_TI_FILE_EXPORT), T("menu.advanced.dump_ini_settings", "Dump Ini Settings")))
		Util::DumpSettingsOptions();
	if (const auto logPath = Util::PathHelpers::GetLogPath(); !logPath.empty()) {
		ImGui::SameLine();
		if (Util::LabeledButton("##OpenLogs", Icons::TI(MenuIcons::kLogs), T("menu.advanced.open_logs", "Open Logs")))
			ShellExecuteA(NULL, "open", logPath.string().c_str(), NULL, NULL, SW_SHOWNORMAL);
	}
}

void AdvancedSettingsRenderer::RenderShaderDebugSection()
{
	Util::DrawSectionHeader(T("menu.advanced.texture_viewer", "Texture Viewer"));
	TextureViewer::DrawPanel();
}

void AdvancedSettingsRenderer::RenderDeveloperSection()
{
	auto shaderCache = globals::shaderCache;
	auto state = globals::state;

	if (ImGui::Checkbox(T("menu.advanced.enable_developer_mode", "Enable Developer Mode"), &state->enableDeveloperMode)) {
		logger::info("Developer Mode {}", state->enableDeveloperMode ? "enabled" : "disabled");
	}
	Util::HoverTip(T("menu.advanced.enable_developer_mode_tooltip",
		"Unlocks developer-only options and tooling. "
		"Also enabled automatically when Log Level is debug or trace. "
		"Use at your own risk."));
	if (!state->enableDeveloperMode && state->GetLogLevel() <= spdlog::level::debug) {
		ImGui::TextDisabled("%s", T("menu.advanced.developer_mode_via_log_level",
									  "Currently active because Log Level is debug/trace."));
	}

	ImGui::Spacing();

	bool useFileWatcher = shaderCache->UseFileWatcher();
	if (ImGui::Checkbox(T("menu.advanced.enable_file_watcher", "Enable File Watcher"), &useFileWatcher)) {
		shaderCache->SetFileWatcher(useFileWatcher);
	}
	Util::HoverTip(T("menu.advanced.enable_file_watcher_tooltip",
		"Automatically recompile shaders on file change. "
		"Intended for developing."));

	Util::CheckboxTip(T("menu.advanced.frame_annotations", "Frame Annotations"), &state->frameAnnotations, T("menu.advanced.frame_annotations_tooltip", "Enable detailed frame annotations for debugging render passes and draw calls."));

	if (Util::LabeledButton("##DumpDefaults", Icons::TI(ICON_TI_FILE_EXPORT), T("menu.advanced.dump_feature_defaults", "Dump All Feature Defaults to JSON"))) {
		if (const auto path = state->DumpFeatureDefaults(); !path.empty())
			Util::FileHelpers::OpenWithShell(path);
	}
	Util::HoverTip(T("menu.advanced.dump_feature_defaults_tooltip",
		"Writes every feature's built-in default settings to FeatureDefaults.json and opens it. "
		"Defaults come from the running build; Baseline packs and your edits are not included."));

	if (state->IsDeveloperMode() && globals::features::cameraLatencyFix.loaded) {
		Util::SeparatorTextWithFont(globals::features::cameraLatencyFix.GetDisplayName().c_str(), Menu::FontRole::Subheading);
		globals::features::cameraLatencyFix.DrawDeveloperOptions();
	}

	ImGui::Spacing();
	DrawShaderStoreDetails(shaderCache);

	// Engine object addresses, for attaching a debugger; each button copies its address
	Util::SeparatorTextWithFont(T("menu.advanced.addresses", "Addresses"), Menu::FontRole::Subheading);
	{
		auto Renderer = CS_ENGINE_READ(Renderer, Other, globals::game::renderer);
		auto BSShaderAccumulator = *CS_ENGINE_READ(Accumulator, Other, globals::game::currentAccumulator).get();
		auto RendererShadowState = CS_ENGINE_READ(ShadowState, Other, globals::game::shadowState);
		ADDRESS_NODE(Renderer);
		ADDRESS_NODE(BSShaderAccumulator);
		ADDRESS_NODE(RendererShadowState);
	}

	// Build statistics are niche, so they come last

	if (ImGui::TreeNodeEx(T("menu.advanced.statistics", "Statistics"))) {
		std::string shaderStatsString = shaderCache->GetShaderStatsString();
		ImGui::Text("%s", std::vformat(T("menu.advanced.shader_compiler_stats", "Shader Compiler : {}"), std::make_format_args(shaderStatsString)).c_str());

		// Derived parallelism metrics are computed lazily on demand and only shown
		// once compilation has completed to avoid per-frame analysis while compiling.
		if (!shaderCache->IsCompiling()) {
			auto parallelism = shaderCache->GetParallelismStats();
			if (parallelism.has_value()) {
				const auto& p = parallelism.value();
				ImGui::Spacing();
				ImGui::TextDisabled(T("menu.advanced.parallelism_header", "Parallelism (derived from %zu compiled tasks)"), p.sampleCount);
				Util::HoverTip(T("menu.advanced.parallelism_tooltip_1", "Computed lazily from the last completed build."));
				ImGui::Text("%s", T("menu.advanced.parallelism_tooltip_2", "Only evaluated when this Statistics section is open."));
				ImGui::Text(T("menu.advanced.work_metric", "Work (W, sum of task wall times): %s"), Util::FormatDuration(p.workMs).c_str());
				Util::HoverTip(T("menu.advanced.work_tooltip_1", "Total compile work: sum of all per-shader wall-clock compile times."));
				ImGui::Text("%s", T("menu.advanced.work_tooltip_2", "This is not CPU time; it is accumulated task elapsed time."));
				ImGui::Text("%s", T("menu.advanced.work_tooltip_3", "Equivalent serial time on one worker if overhead stayed the same."));
				ImGui::Text(T("menu.advanced.span_metric", "Span (S, longest): %s"), Util::FormatDuration(p.spanMs).c_str());
				Util::HoverTip(T("menu.advanced.span_tooltip_1", "Critical-path lower bound, approximated by the single slowest shader."));
				ImGui::Text("%s", T("menu.advanced.span_tooltip_2", "Even infinite cores cannot finish faster than this."));
				ImGui::Text(T("menu.advanced.makespan_metric", "Makespan (T_p): %s"), Util::FormatDuration(p.makespanMs).c_str());
				Util::HoverTip(T("menu.advanced.makespan_tooltip", "Observed wall-clock duration for the full shader build."));
				ImGui::Text(T("menu.advanced.queue_wait_metric", "Queue wait (avg/max): %s / %s"),
					Util::FormatDuration(p.avgQueueWaitMs).c_str(),
					Util::FormatDuration(p.maxQueueWaitMs).c_str());
				Util::HoverTip(T("menu.advanced.queue_wait_tooltip_1", "Time spent waiting in the ready queue before a worker started compilation."));
				ImGui::Text("%s", T("menu.advanced.queue_wait_tooltip_2", "Useful for identifying scheduler-induced delay separate from compile cost."));
				ImGui::Text(T("menu.advanced.avg_parallelism_metric", "Average parallelism (W/S): %.2fx"), p.avgParallelism);
				Util::HoverTip(T("menu.advanced.avg_parallelism_tooltip_1", "Average useful concurrency in this workload."));
				ImGui::Text("%s", T("menu.advanced.avg_parallelism_tooltip_2", "Roughly the worker count where adding more cores gives diminishing returns."));
				ImGui::Text(T("menu.advanced.infinite_core_efficiency_metric", "Infinite-core efficiency (S/T_p): %.1f%%"), 100.0 * p.infiniteCoreEfficiency);
				Util::HoverTip(T("menu.advanced.infinite_core_efficiency_tooltip_1", "How close runtime is to the infinite-core lower bound."));
				// Passed as the format on purpose: the translated strings carry an escaped percent sign
				ImGui::TextUnformatted(T("menu.advanced.infinite_core_efficiency_tooltip_2", "100% means T_p == S."));
				ImGui::Text(T("menu.advanced.infinite_core_gap_metric", "Infinite-core gap: %.1f%%"), p.infiniteCoreGapPercent);
				Util::HoverTip(T("menu.advanced.infinite_core_gap_tooltip_1", "Distance from ideal infinite-core time."));
				ImGui::Text("%s", T("menu.advanced.infinite_core_gap_tooltip_2", "Defined as 100 * (1 - S / T_p). Lower is better."));

				ImGui::Spacing();
				ImGui::TextDisabled("%s", T("menu.advanced.infinite_core_efficiency", "Infinite-core efficiency"));
				float efficiency = static_cast<float>(std::clamp(p.infiniteCoreEfficiency, 0.0, 1.0));
				double efficiencyPercent = 100.0 * p.infiniteCoreEfficiency;
				std::string efficiencyProgress = std::vformat(T("menu.advanced.efficiency_progress", "{:.1f}% efficient / {:.1f}% gap"), std::make_format_args(efficiencyPercent, p.infiniteCoreGapPercent));
				ImGui::ProgressBar(efficiency, ImVec2(-1.0f, 0.0f), efficiencyProgress.c_str());

				ImGui::Spacing();
				ImGui::TextDisabled("%s", T("menu.advanced.relative_durations", "Relative durations (normalized)"));
				double maxMs = std::max({ p.workMs, p.spanMs, p.makespanMs, 1.0 });
				auto drawRelativeBar = [maxMs](const char* label, double value) {
					float ratio = static_cast<float>(std::clamp(value / maxMs, 0.0, 1.0));
					ImGui::TextUnformatted(label);
					ImGui::SameLine();
					std::string duration = Util::FormatDuration(value);
					double percent = 100.0 * ratio;
					std::string progressText = std::vformat(T("menu.advanced.relative_bar_format", "{} ({:.1f}%)"), std::make_format_args(duration, percent));
					ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), progressText.c_str());
				};
				drawRelativeBar(T("menu.advanced.span_label", "Span (S)"), p.spanMs);
				drawRelativeBar(T("menu.advanced.makespan_label", "Makespan (T_p)"), p.makespanMs);
				drawRelativeBar(T("menu.advanced.work_label", "Work (W)"), p.workMs);
			}
		}

		// Top-3 slowest shaders from the last build
		auto topSlow = shaderCache->GetTopSlowTasks(3);
		if (!topSlow.empty()) {
			ImGui::Spacing();
			ImGui::TextDisabled(T("menu.advanced.top_slowest_shaders", "Top %zu Slowest Shaders (last build)"), topSlow.size());
			for (size_t i = 0; i < topSlow.size(); ++i) {
				const auto& rec = topSlow[i];
				ImGui::Text(T("menu.advanced.shader_slow_entry", "#%zu  %s  (weight %d)"), i + 1,
					Util::FormatDuration(rec.elapsedMs).c_str(), rec.priority);
				ImGui::SameLine();
				ImGui::TextDisabled("%s", rec.key.c_str());
				if (ImGui::IsItemHovered()) {
					Util::HoverTip(rec.key.c_str());
				}
				// Allow copying the full key with a right-click
				if (ImGui::BeginPopupContextItem(std::format("##slowcopy{}", i).c_str())) {
					if (ImGui::MenuItem(T("menu.advanced.copy_key", "Copy key"))) {
						ImGui::SetClipboardText(rec.key.c_str());
					}
					ImGui::EndPopup();
				}
			}
		}

		ImGui::TreePop();
	}
}

/**
 * @brief True while in a loaded game (not the main menu) with a menu open, the things the console needs. The ImGui frame may run off
 * the main thread, so the main menu comes from the menu event flags, not the UI's menu map.
 */
static bool CanRunConsoleCommands()
{
	auto ui = CS_ENGINE_READ(UI, Other, RE::UI::GetSingleton());
	auto player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
	return ui && !ui->menuStack.empty() && !Util::MenuState::Open(Util::MenuState::Menu::Main) && player && player->GetParentCell();
}

void AdvancedSettingsRenderer::RunTestConditions()
{
	// Console commands and the engine state they read run on the game thread.
	GameThread::Write(GameWrite::kTestConditions, [] {
		if (!CanRunConsoleCommands())
			return;
		RE::Console::ExecuteCommand("player.setav speedmult 1000");
		RE::Console::ExecuteCommand("tgm");
		RE::Console::ExecuteCommand("tcl");
		EditorWindow::GetSingleton()->PauseTime();
		RE::Console::ExecuteCommand("set gamehour to 12");
		RE::Console::ExecuteCommand("coc whiterun");
		RE::Console::ExecuteCommand("fw 81a");
	});
}

const char* AdvancedSettingsRenderer::GetTestConditionsTooltip()
{
	return T("menu.advanced.test_conditions_tooltip",
		"Sets up the player for testing by running these console commands:\n"
		"  player.setav speedmult 1000 - move very fast\n"
		"  tgm - god mode\n"
		"  tcl - no collision (fly through the world)\n"
		"  set gamehour to 12 - noon, with time paused\n"
		"  coc whiterun - teleport to Whiterun\n"
		"  fw 81a - force weather 81A\n"
		"Only runs in a loaded game (not the main menu) while a menu is open.");
}

namespace
{
	// tai and tcl are toggles, so they run once per loaded game; a repeat press must not undo them.
	bool freezeTogglesApplied = false;
}

void AdvancedSettingsRenderer::ResetDevelopmentConditionsState()
{
	freezeTogglesApplied = false;
}

void AdvancedSettingsRenderer::RunDevelopmentConditions()
{
	// As RunTestConditions: on the game thread, which also owns freezeTogglesApplied.
	GameThread::Write(GameWrite::kDevelopmentConditions, [] {
		auto player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
		if (!player || !player->GetParentCell())
			freezeTogglesApplied = false;
		if (!CanRunConsoleCommands())
			return;
		RE::Console::ExecuteCommand("player.setav speedmult 500");
		if (!freezeTogglesApplied) {
			RE::Console::ExecuteCommand("tai");
			// prid 14 selects the player (form ID 0x14) so tcl cannot act on a leftover console selection
			RE::Console::ExecuteCommand("prid 14");
			RE::Console::ExecuteCommand("tcl");
			freezeTogglesApplied = true;
		}
		EditorWindow::GetSingleton()->PauseTime();
		RE::Console::ExecuteCommand("set gamehour to 12");
		RE::Console::ExecuteCommand("fw 81a");
		// Stops the idle auto-vanity camera from orbiting the player
		if (auto* vanityDelay = CS_ENGINE_READ(Ini, Other, RE::GetINISetting("fAutoVanityModeDelay:Camera")))
			vanityDelay->data.f = 99999.0f;
	});
}

const char* AdvancedSettingsRenderer::GetDevelopmentConditionsTooltip()
{
	return T("menu.advanced.development_conditions_tooltip",
		"Freezes the world for development and agent use, without moving the player:\n"
		"  player.setav speedmult 500 - move fast\n"
		"  tai - disable AI\n"
		"  tcl - no collision\n"
		"  timescale 0 - time paused\n"
		"  set gamehour to 12 - noon\n"
		"  fw 81a - force weather 81A\n"
		"  fAutoVanityModeDelay - stops the idle camera spin\n"
		"Only runs in a loaded game (not the main menu) while a menu is open.");
}

void AdvancedSettingsRenderer::RenderTestingSection()
{
	// A/B Testing settings
	auto* abTestingManager = ABTestingManager::GetSingleton();
	abTestingManager->DrawSettingsUI();

	// Developer mode: the issue tests and the one-click test scene
	if (globals::state->IsDeveloperMode()) {
		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();
		FeatureIssues::Test::DrawDeveloperModeTestingUI();

		ImGui::Spacing();
		if (Util::Button(T("menu.advanced.vram_attribution", "VRAM Attribution")))
			RenderGraphMemory::OpenWindow();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("menu.advanced.vram_attribution_tooltip",
				"Every render graph resource with its owner and size, by owner, source or heap, reconciled against the driver's "
				"heap usage."));
		ImGui::SameLine();
		if (Util::Button(T("menu.advanced.vram_dump", "Dump VRAM Attribution"))) {
			const auto path = Vram::WriteJson(::Switches::Directory());
			if (path.empty())
				logger::warn("[VRAM] Could not write the VRAM attribution dump");
			else
				logger::info("[VRAM] Wrote VRAM attribution to {}", path.string());
		}
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("menu.advanced.vram_dump_tooltip",
				"Writes every resource, heap and reconciliation line as JSON next to the Community Shaders log, for comparing runs."));
		ImGui::SameLine();
		if (Util::Button(T("menu.advanced.memory_dump", "Dump System Memory Owners")))
			RenderGraph::Frame::Detach(RenderGraph::Frame::Executor::Streaming, "MemoryOwners",
				[] { logger::info("[Memory] who holds the process's memory: {}", Diagnostics::Memory::WriteFiles()); });
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("menu.advanced.memory_dump_tooltip",
				"Writes who holds the game's system memory next to the Community Shaders log: allocators, modules, mapped files and video "
				"memory. With the switch CS_MEMORY_PROFILE=1 also whose code allocated it."));

		ImGui::Spacing();
		if (Util::LabeledButton("##TestConditions", Icons::TI(MenuIcons::kTestScene), T("menu.advanced.test_conditions", "Test Conditions")))
			RunTestConditions();
		Util::AddTooltip(GetTestConditionsTooltip());

		if (Util::LabeledButton("##DevelopmentConditions", Icons::TI(MenuIcons::kTestScene), T("menu.advanced.development_conditions", "Development Conditions")))
			RunDevelopmentConditions();
		Util::AddTooltip(GetDevelopmentConditionsTooltip());
	}
}
