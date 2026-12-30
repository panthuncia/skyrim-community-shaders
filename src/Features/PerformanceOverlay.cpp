/**
 * @file PerformanceOverlay.cpp
 * @brief Real-time performance monitoring system for Skyrim Community Shaders
 *
 * This module provides comprehensive performance monitoring capabilities including:
 * - Real-time FPS and frame time tracking with configurable update intervals
 * - Scene draw calls by view
 * - VRAM usage monitoring with visual progress bars
 * - Frame time graphs for pre and post-frame generation analysis
 * - A/B testing support for performance comparison between configurations
 * - Color-coded performance metrics with customizable thresholds
 * - Movable overlay window with persistent positioning
 *
 * The overlay integrates with the A/B testing system to provide live performance
 * comparisons between different shader configurations, helping users optimize
 * their setup for maximum performance while maintaining visual quality.
 *
 */

#include "PerformanceOverlay.h"
#include "CSEditor/Browser/BrowserWidgets.h"
#include "CSEditor/SceneManager/SceneSettingsManager.h"
#include "Feature.h"
#include "Features/DrawcallLimitFix.h"
#include "Features/PerformanceOverlay/ABTesting/ABTesting.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Streamline.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "IconsTabler.h"
#include "Input/InputThread.h"
#include "Menu.h"
#include "Menu/ProfilingRenderer.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"
#include "Utils/FrameTiming.h"
#include "Utils/Game.h"
#include "Utils/Switches.h"
#include "Utils/UI.h"

#define I18N_KEY_PREFIX "feature.perf_overlay."

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <magic_enum/magic_enum.hpp>
#include <map>
#include <numeric>
#include <span>
#include <utility>

// --- Constants ---
constexpr float kDefaultFPS = 60.0f;
constexpr float kDefaultFrameTimeMs = 1000.0f / kDefaultFPS;

// --- Helper Structures and Functions ---

/**
 * @brief A graph's top, within a_floor and a_ceiling: a little over the longest value in the history and at least twice the average, so
 * small jitter doesn't fill the graph. It grows at once to show a spike and shrinks slowly.
 */
static float GraphTop(std::span<const float> a_history, float a_current, float a_empty, float a_floor, float a_ceiling)
{
	double sum = 0.0;
	std::size_t n = 0;
	float longest = 0.0f;
	for (float v : a_history) {
		if (v <= 0.0f)
			continue;
		sum += v;
		++n;
		longest = (std::max)(longest, v);
	}
	const float avg = n ? static_cast<float>(sum / static_cast<double>(n)) : a_empty;
	const float top = std::clamp((std::max)(avg * 2.0f, longest * 1.1f), a_floor, a_ceiling);
	return top > a_current ? top : a_current + PerformanceOverlay::Settings::kSmoothingFactor * (top - a_current);
}

static bool IsTotal(const DrawCallRow& a_row)
{
	return a_row.shaderType == magic_enum::enum_integer(SpecialShaderType::Total);
}

struct SummaryText
{
	const char* label;
	const char* tooltip;
};

/** @brief For the draw call table and an A/B test's results. */
static SummaryText SummaryTextOf(SpecialShaderType a_type)
{
	switch (a_type) {
	case SpecialShaderType::CSPasses:
		return { T(TKEY("summary_passes"), "CS Passes:"), T(TKEY("summary_passes_tooltip"), "GPU time of Community Shaders' passes.") };
	case SpecialShaderType::Total:
		return { T(TKEY("summary_total"), "Total:"), T(TKEY("summary_total_tooltip"), "Total frame time.") };
	}
	return { "", "" };
}

// Helper function to create metric columns with consistent formatting
auto MakeMetricColumn(const auto& theme, auto valueGetter, auto colorGetter, auto formatter, const Util::ColoredTextLines& legend, const Util::ColoredTextLines* cellLegend = nullptr)
{
	return [theme, valueGetter, colorGetter, formatter, legend, cellLegend](const DrawCallRow& row, int) {
		using ValueType = decltype(valueGetter(row));
		if constexpr (std::is_same_v<ValueType, std::optional<float>>) {
			if (!valueGetter(row).has_value()) {
				ImGui::TextDisabled("-");
				return;
			}
			float value = *valueGetter(row);
			ImVec4 color = colorGetter(theme, value, row);
			std::string valueStr = formatter(value, row);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::Text("%s", valueStr.c_str());
			ImGui::PopStyleColor();
		} else {
			float value = valueGetter(row);
			ImVec4 color = colorGetter(theme, value, row);
			std::string valueStr = formatter(value, row);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::Text("%s", valueStr.c_str());
			ImGui::PopStyleColor();
		}
		if (ImGui::IsItemHovered()) {
			if (auto _tt = Util::HoverTooltipWrapper()) {
				const Util::ColoredTextLines& useLegend = cellLegend ? *cellLegend : legend;
				Util::DrawColoredMultiLineTooltip(useLegend);
			}
		}
	};
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PerformanceOverlay::Settings,
	ShowWeatherPicker,
	ShowDrawCalls,
	ShowVRAM,
	ShowCSPasses,
	ShowPassBreakdown,
	ShowFPS,
	ShowPreFGFrameTimeGraph,
	ShowPostFGFrameTimeGraph,
	ShowUpdateGraph,
	ShowInputGraph,
	UpdateInterval,
	FrameHistorySize,
	TextSize,
	BackgroundOpacity,
	ShowBorder,
	Position,
	PositionSet,
	Style,
	TargetFPS,
	ColorCodeValues,
	HighlightStutters,
	HiddenProfilerGroups)

// ============================================================================
// VIRTUAL OVERRIDES (Feature.h interface)
// ============================================================================

void PerformanceOverlay::DrawSettings()
{
	// The overlay itself is switched on and off by the power button on the Profiling page's card

	const auto weatherPicker = [&] {
		// Independent of the performance overlay: works with the overlay switched off.
		ImGui::Checkbox(T(TKEY("show_weather_picker"), "Enable Weather Picker Widget"), &this->settings.ShowWeatherPicker);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("show_weather_picker_tooltip"), "Opens the weather picker, with weather details and rain & wetness analysis,\nin a separate window that stays open even when the main menu is closed."));
		}
	};

	if (!IsOverlayVisible()) {
		weatherPicker();
		return;
	}

	{
		Util::SectionCard card("##OverlayStyle", ICON_TI_CHART_BAR, T(TKEY("style"), "Style"));
		const std::array<const char*, static_cast<size_t>(PerfOverlayStyle::Count)> styleLabels = {
			T(TKEY("style_classic"), "Classic"),
			T(TKEY("style_osd"), "OSD"),
			T(TKEY("style_compact_bar"), "Compact Bar"),
			T(TKEY("style_analysis"), "Analysis"),
			T(TKEY("style_minimal"), "Minimal"),
		};
		const std::array<const char*, static_cast<size_t>(PerfOverlayStyle::Count)> styleHints = {
			T(TKEY("style_classic_hint"), "The original layout, with the draw call table and render pass graph."),
			T(TKEY("style_osd_hint"), "An on-screen display in the style of hardware monitors: coloured labels, aligned values and a spike-style frametime graph."),
			T(TKEY("style_compact_bar_hint"), "One slim line of key numbers with a small sparkline. Takes the least room."),
			T(TKEY("style_analysis_hint"), "Now / Avg / Min / Max for each metric over the last 5 seconds, with a framed graph and a target frametime line."),
			T(TKEY("style_minimal_hint"), "A single large FPS number with frametime and 1% low beneath it."),
		};
		int style = static_cast<int>(GetStyle());
		if (Util::SegmentedControl("##OverlayStyleSelect", styleLabels.data(), static_cast<int>(styleLabels.size()), style))
			this->settings.Style = style;
		Util::SettingHint(styleHints[static_cast<size_t>(style)], false);

		if (GetStyle() != PerfOverlayStyle::Classic) {
			Util::SettingColumns columns("##OverlayStyleColumns", 3, 9.0f);
			Util::FitNextItemWithLabel(T(TKEY("target_fps"), "Target FPS"));
			ImGui::SliderFloat(T(TKEY("target_fps"), "Target FPS"), &this->settings.TargetFPS, Settings::kMinTargetFPS, Settings::kMaxTargetFPS, "%.0f", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted(T(TKEY("target_fps_tooltip"), "The frame rate you aim for. Readouts turn amber below 95% of it and red below 75%, and the graph draws a line at its frametime."));
			columns.Next();
			ImGui::Checkbox(T(TKEY("color_code_values"), "Colour-Code Values"), &this->settings.ColorCodeValues);
			columns.Next();
			ImGui::Checkbox(T(TKEY("highlight_stutters"), "Highlight Stutters"), &this->settings.HighlightStutters);
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted(T(TKEY("highlight_stutters_tooltip"), "Draws graph spikes red when a frame takes more than twice the smoothed frametime."));
		}
	}

	{
		Util::SectionCard card("##OverlayDisplay", ICON_TI_EYE, T(TKEY("display_options"), "Display Options"));
		Util::SettingColumns columns("##OverlayDisplayColumns", 3, 9.0f);
		ImGui::Checkbox(T(TKEY("show_fps"), "Show FPS Counter"), &this->settings.ShowFPS);
		ImGui::Checkbox(T(TKEY("show_draw_calls"), "Show Draw Calls"), &this->settings.ShowDrawCalls);
		columns.Next();
		ImGui::Checkbox(T(TKEY("show_vram"), "Show VRAM Usage"), &this->settings.ShowVRAM);
		ImGui::Checkbox(T(TKEY("show_pass_breakdown"), "Show Pass Breakdown"), &this->settings.ShowPassBreakdown);
		Util::HoverTip(T(TKEY("show_pass_breakdown_tooltip"), "Times every render pass on the GPU and shows each one's cost in the overlay."));
		if (this->settings.ShowPassBreakdown)
			ImGui::Checkbox(T(TKEY("show_cs_passes"), "Show CS Render Passes"), &this->settings.ShowCSPasses);
		columns.Next();
		bool isFrameGenerationActive = globals::features::upscaling.IsFrameGenerationActive();
		if (this->settings.ShowFPS && isFrameGenerationActive) {
			ImGui::Checkbox(T(TKEY("show_render_graph"), "Show Render Frametime Graph"), &this->settings.ShowPreFGFrameTimeGraph);

			ImGui::Checkbox(T(TKEY("show_true_graph"), "Show True Frametime Graph"), &this->settings.ShowPostFGFrameTimeGraph);
			if (ImGui::IsItemHovered()) {
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::Text("%s", T(TKEY("true_graph_tooltip"), "True timing is the presented frame interval. The frame-generation backend reports how many frames it actually presented; where it publishes no count, the interval is derived from the render frame time and the reported multiplier."));
				}
			}
		} else if (this->settings.ShowFPS) {
			ImGui::Checkbox(T(TKEY("show_frametime_graph"), "Show Frametime Graph"), &this->settings.ShowPreFGFrameTimeGraph);
		}
		if (this->settings.ShowFPS) {
			ImGui::Checkbox(T(TKEY("show_update_graph"), "Show Game Update Graph"), &this->settings.ShowUpdateGraph);
			Util::HoverTip(T(TKEY("show_update_graph_tooltip"), "The time between game updates (passes of the game's main loop), with the update rate. Uneven updates show as spikes even when the frame rate is steady."));
			if (Input::Thread::Running()) {
				ImGui::Checkbox(T(TKEY("show_input_graph"), "Show Input Rate Graph"), &this->settings.ShowInputGraph);
				Util::HoverTip(T(TKEY("show_input_graph_tooltip"), "Mouse events a second as the input thread reads them, at each rendered frame. The mouse reports only while it moves; a steady line at the mouse's polling rate is what late look draws from."));
			}
		}
		weatherPicker();
		if (this->settings.ShowPassBreakdown) {
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(Menu::GetSingleton()->GetTheme().StatusPalette.Warning, "%s",
				T(TKEY("pass_breakdown_warning"), "While the pass breakdown is shown, the game runs slower: timing every pass costs about 1-2 ms of GPU time a frame on NVIDIA cards. Turn it off when you are not reading it."));
			ImGui::PopTextWrapPos();
		}
	}

	// Collapsed by default: a chip per feature takes several rows
	if (this->settings.ShowPassBreakdown && this->settings.ShowCSPasses && ImGui::CollapsingHeader(T(TKEY("pass_filter"), "Pass Filter")))
		DrawProfilerGroupFilter();

	{
		Util::SectionCard card("##OverlayAppearance", ICON_TI_PALETTE, T(TKEY("appearance"), "Appearance"));
		{
			Util::SettingColumns columns("##OverlayAppearanceColumns", 2, 14.0f);
			Util::FitNextItemWithLabel(T(TKEY("text_size"), "Text Size"));
			ImGui::SliderFloat(T(TKEY("text_size"), "Text Size"), &this->settings.TextSize, 0.8f, 1.2f, "%.2f");
			Util::FitNextItemWithLabel(T(TKEY("bg_opacity"), "Background Opacity"));
			ImGui::SliderFloat(T(TKEY("bg_opacity"), "Background Opacity"), &this->settings.BackgroundOpacity, 0.0f, 1.0f, "%.2f");
			columns.Next();
			Util::FitNextItemWithLabel(T(TKEY("update_interval"), "FPS Smoothing"));
			ImGui::SliderFloat(T(TKEY("update_interval"), "FPS Smoothing"), &this->settings.UpdateInterval, 0.001f, PerformanceOverlay::Settings::kMaxUpdateInterval, "%.2f s");
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted(T(TKEY("update_interval_tooltip"), "How long the FPS readout averages over, and how often it refreshes. Higher values steady it, lower values follow changes faster. Avg and 1% low refresh at this rate too."));
			Util::FitNextItemWithLabel(T(TKEY("frame_history_size"), "Frame History Size"));
			ImGui::SliderInt(T(TKEY("frame_history_size"), "Frame History Size"), &this->settings.FrameHistorySize,
				this->settings.kMinFrameHistorySize, this->settings.kMaxFrameHistorySize, "%d", ImGuiSliderFlags_AlwaysClamp);
		}

		// Position is part of the appearance: the buttons share a line with the border toggle
		ImGui::Checkbox(T(TKEY("show_border"), "Show Border"), &this->settings.ShowBorder);
		ImGui::SameLine();
		if (Util::Button(T(TKEY("reset_position"), "Reset Position"))) {
			this->settings.PositionSet = false;
		}
		ImGui::SameLine();
		if (Util::Button(T(TKEY("restore_defaults"), "Restore Defaults"))) {
			RestoreDefaultSettings();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(T(TKEY("restore_defaults_tooltip"), "Restores Performance Overlay settings to defaults, including graphs, appearance, and update intervals."));
		}
	}
}

bool PerformanceOverlay::IsProfilerGroupShown(std::string_view group) const
{
	return std::ranges::find(this->settings.HiddenProfilerGroups, group) == this->settings.HiddenProfilerGroups.end();
}

void PerformanceOverlay::SetProfilerGroupShown(std::string_view group, bool shown)
{
	auto& hidden = this->settings.HiddenProfilerGroups;
	if (shown == IsProfilerGroupShown(group))
		return;
	if (shown)
		std::erase(hidden, group);
	else
		hidden.emplace_back(group);

	// Also reached from other features' pages, where nothing tracks this feature's edits.
	globals::sceneSettingsManager->CaptureExternalFeatureChanges(this, true);
	globals::state->CheckFeatureSettingsChanged(this);
	globals::state->InvalidateEditsUnderBaselines(this);
}

bool PerformanceOverlay::IsOverlayVisible() const
{
	return globals::menu->GetSettings().ShowPerformanceOverlay;
}

void PerformanceOverlay::SetShowInOverlay(bool shown)
{
	auto& menuSettings = globals::menu->GetSettings();
	if (menuSettings.ShowPerformanceOverlay == shown)
		return;
	menuSettings.ShowPerformanceOverlay = shown;
	// The hotkey works with the menu closed, so don't wait for it to close.
	globals::state->SaveCoreSettings(::State::SELF_SAVING_SETTINGS);
}

void PerformanceOverlay::DrawProfilerGroupFilter()
{
	// Groups reporting now, then hidden ones that are not, so those can still be shown again.
	auto groups = ProfilingRenderer::GetActiveGroups();
	for (const auto& group : this->settings.HiddenProfilerGroups) {
		if (std::ranges::find(groups, group) == groups.end())
			groups.push_back(group);
	}

	Util::SettingHint(T(TKEY("pass_filter_hint"), "Pick which features' passes the graph shows. Right-click a group on the Profiling page, or use a feature's cost chip, to do the same."), false);
	if (groups.empty()) {
		ImGui::TextDisabled("%s", T("menu.profiling.no_timing_data_world", "No timing data available (enter game world)"));
		return;
	}

	// Listed by the name shown, as (label, group) pairs
	std::vector<std::pair<std::string, std::string>> chips;
	chips.reserve(groups.size());
	for (const auto& group : groups)
		chips.emplace_back(ProfilingRenderer::GetGroupDisplayName(group), group);
	std::ranges::sort(chips);

	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	bool first = true;
	for (const auto& [label, group] : chips) {
		if (!first)
			BrowserUI::SameLineIfFits(BrowserUI::MeasureChip(label.c_str(), false) + spacing);
		first = false;
		ImGui::PushID(group.c_str());
		const bool shown = IsProfilerGroupShown(group);
		if (BrowserUI::FilterChip("##ProfilerGroup", { .label = label.c_str() }, shown))
			SetProfilerGroupShown(group, !shown);
		ImGui::PopID();
	}

	const bool anyHidden = !this->settings.HiddenProfilerGroups.empty();
	{
		Util::DisableGuard disable(!anyHidden);
		if (Util::Button(T(TKEY("show_all_passes"), "Show All")))
			this->settings.HiddenProfilerGroups.clear();
	}
	ImGui::SameLine();
	{
		const bool allHidden = std::ranges::none_of(groups, [this](const std::string& group) { return IsProfilerGroupShown(group); });
		Util::DisableGuard disable(allHidden);
		if (Util::Button(T(TKEY("hide_all_passes"), "Hide All")))
			this->settings.HiddenProfilerGroups = groups;
	}
}

void PerformanceOverlay::SaveSettings(json& j)
{
	// Persist all overlay settings to JSON
	j = this->settings;  // uses NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT
}

void PerformanceOverlay::LoadSettings(json& j)
{
	try {
		// Load all settings from JSON (missing fields use defaults)
		this->settings = j.get<PerformanceOverlay::Settings>();
	} catch (...) {
		// Fallback to defaults if JSON is invalid
		this->settings = PerformanceOverlay::Settings{};
	}
	this->settings.FrameHistorySize = std::clamp(this->settings.FrameHistorySize, Settings::kMinFrameHistorySize, Settings::kMaxFrameHistorySize);
	this->settings.Style = std::clamp(this->settings.Style, 0, static_cast<int>(PerfOverlayStyle::Count) - 1);
	this->settings.TargetFPS = std::isfinite(this->settings.TargetFPS) ? std::clamp(this->settings.TargetFPS, Settings::kMinTargetFPS, Settings::kMaxTargetFPS) : Settings{}.TargetFPS;
	this->settings.UpdateInterval = std::isfinite(this->settings.UpdateInterval) ? std::clamp(this->settings.UpdateInterval, 0.001f, Settings::kMaxUpdateInterval) : Settings{}.UpdateInterval;
	// Hand-edited configs: drop empty and repeated groups
	auto& hidden = this->settings.HiddenProfilerGroups;
	std::erase_if(hidden, [](const std::string& group) { return group.empty(); });
	std::ranges::sort(hidden);
	hidden.erase(std::unique(hidden.begin(), hidden.end()), hidden.end());
	// Ensure history buffers match loaded size
	this->state.frameTimeHistory.Resize(this->settings.FrameHistorySize);
	this->state.postFGFrameTimeHistory.Resize(this->settings.FrameHistorySize);
}

void PerformanceOverlay::RestoreDefaultSettings()
{
	this->settings = PerformanceOverlay::Settings{};
	// Reset runtime buffers/state to match defaults
	this->state.frameTimeHistory.Resize(this->settings.FrameHistorySize);
	this->state.postFGFrameTimeHistory.Resize(this->settings.FrameHistorySize);
	this->state.smoothFps = 0.0f;
	this->state.smoothFrameTimeMs = 0.0f;
	this->state.postFGSmoothFps = 0.0f;
	this->state.postFGSmoothFrameTimeMs = 0.0f;
	this->state.smoothedMaxFrameTime = 50.0f;
}

void PerformanceOverlay::DataLoaded()
{
	this->state.frameTimeHistory.Resize(this->settings.FrameHistorySize);
	this->state.postFGFrameTimeHistory.Resize(this->settings.FrameHistorySize);
}

void PerformanceOverlay::DrawOverlay()
{
	auto* menu = Menu::GetSingleton();

	if (!globals::state || !menu) {
		return;
	}
	if (!ImGui::GetCurrentContext()) {
		return;
	}
	if (!IsOverlayVisible()) {
		return;
	}

	if (GetStyle() != PerfOverlayStyle::Classic) {
		DrawStyledOverlay();
		return;
	}

	// Build draw call rows ONCE per frame and reuse
	// Only the pass breakdown times passes, as each timed pass costs GPU time.
	auto [mainRows, summaryRows] = this->BuildDrawCallRows(this->settings.ShowPassBreakdown, state.smoothFrameTimeMs);

	// Set window flags - no decoration and only movable when ShowBorder is true
	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoDecoration;

	// Only allow mouse interaction when the main menu is open
	if (!menu->IsOpen()) {
		windowFlags |= ImGuiWindowFlags_NoInputs;
	}

	if (!this->settings.ShowBorder) {
		windowFlags |= ImGuiWindowFlags_NoBackground;
	} else {
		windowFlags &= ~ImGuiWindowFlags_NoDecoration;
		windowFlags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;
	}

	// Set background opacity
	ImGui::PushStyleColor(ImGuiCol_WindowBg,
		ImVec4(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).x,
			ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).y,
			ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).z,
			this->settings.BackgroundOpacity));

	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, this->settings.ShowBorder ? ImGui::GetStyle().WindowBorderSize : 0.0f);

	const float scale = Util::GetUIScale();

	// Default placement is not a user edit: only a drag saves a position.
	if (this->settings.PositionSet) {
		defaultPlacement.reset();
		ImGui::SetNextWindowPos(this->settings.Position, ImGuiCond_FirstUseEver);
	} else if (!defaultPlacement) {
		// Whole pixels, as ImGui truncates window positions.
		const float defaultPad = std::floor(Settings::kDefaultWindowPadding * scale);
		defaultPlacement = ImVec2(defaultPad, defaultPad);
		ImGui::SetNextWindowPos(*defaultPlacement);
	}

	// Sized to its content every frame, so it shrinks when sections are hidden and ignores a stale saved size
	windowFlags |= ImGuiWindowFlags_AlwaysAutoResize;
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Settings::kClassicWindowPadding.x * scale, Settings::kClassicWindowPadding.y * scale));

	// Create the window
	Util::BeginWithRoundedClose(std::format("{}{}", T(TKEY("overlay_title"), "Performance Overlay"), kWindowId).c_str(), nullptr, windowFlags);

	const ImVec2 placedPos = this->settings.PositionSet ? this->settings.Position : *defaultPlacement;
	if (ImGui::IsWindowAppearing()) {
		ImGui::SetWindowPos(placedPos);
	}

	ImVec2 currentPos = ImGui::GetWindowPos();
	if (currentPos.x != placedPos.x || currentPos.y != placedPos.y) {
		this->settings.Position = currentPos;
		this->settings.PositionSet = true;
	}

	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * scale, 3.0f * scale));
	ImGui::SetWindowFontScale(this->settings.TextSize);

	DrawClassicStyle(mainRows, summaryRows);

	ImGui::PopStyleVar();             // ItemSpacing
	ImGui::SetWindowFontScale(1.0f);  // Reset font scale

	ABTestingManager::GetSingleton()->DrawResults();

	ImGui::End();
	ImGui::PopStyleVar(2);   // WindowPadding, WindowBorderSize
	ImGui::PopStyleColor();  // WindowBg
}
void PerformanceOverlay::DrawFrameTiming(float a_width)
{
	const auto& r = this->state.readout;
	if (r.presentsPerS <= 0.0f && r.rendersPerS <= 0.0f)
		return;
	if (!ImGui::BeginTable("FrameTiming", 3, ImGuiTableFlags_SizingStretchProp, ImVec2(a_width, 0.0f)))
		return;
	ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, ImGui::GetTextLineHeight() * 7);  // i18n-ignore: column id
	ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthFixed, ImGui::GetTextLineHeight() * 5);  // i18n-ignore: column id
	ImGui::TableSetupColumn("##detail");                                                                   // i18n-ignore: column id

	const auto row = [](const char* a_label, const char* a_tooltip, const std::string& a_value, const std::string& a_detail) {
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(a_label);
		Util::HoverTip(a_tooltip);
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(a_value.c_str());
		ImGui::TableNextColumn();
		ImGui::TextDisabled("%s", a_detail.c_str());
	};
	auto* i18n = I18n::GetSingleton();
	const auto ms = [](float a_ms) { return std::format("{:.2f} ms", a_ms); };  // i18n-ignore: unit
	const auto busy = [&](float a_share) {
		return i18n->Format(TKEY("busy"), { { "percent", std::format("{:.0f}", a_share * 100.0f) } }, "{percent}% busy");
	};

	row(T(TKEY("present_interval"), "Present interval"),
		T(TKEY("present_interval_tooltip"), "Time between frames handed to the swap chain, averaged over the update interval, with the longest one. Measured on the submission thread, where the frame is presented."),
		ms(r.presentMs),
		i18n->Format(TKEY("present_max"), { { "max", std::format("{:.1f}", r.maxPresentMs) } }, "max {max} ms"));
	row(r.rendersOnMain ? T(TKEY("main_render_thread"), "Main thread (draws)") : T(TKEY("render_thread"), "Render thread"),
		T(TKEY("render_thread_tooltip"), "CPU time of the thread that renders and presents, per rendered frame, and its share of the wall clock. Wait is the time it spent blocked on the GPU or the display a frame: a wait near the present interval means the GPU sets the pace."),
		ms(r.renderCpuMs),
		i18n->Format(TKEY("render_detail"), { { "busy", busy(r.renderBusy) }, { "wait", std::format("{:.2f}", r.waitMs) } }, "{busy}, wait {wait} ms"));
	if (r.submitBusy > 0.0f)
		row(T(TKEY("submit_thread"), "Submit thread"),
			T(TKEY("submit_thread_tooltip"), "CPU time of the submission thread per rendered frame. It hands the recorded work and the present to the GPU."),
			ms(r.submitCpuMs), busy(r.submitBusy));
	if (!r.rendersOnMain && r.mainBusy > 0.0f)
		row(T(TKEY("main_thread"), "Main thread"),
			T(TKEY("main_thread_tooltip"), "CPU time of the game's main thread per pass of its loop. With the simulation lane decoupled the main thread runs more passes than frames are rendered; lane steps are the passes that advance the simulation."),
			ms(r.mainCpuMs), busy(r.mainBusy));
	row(T(TKEY("passes_frames"), "Passes / frames"),
		T(TKEY("passes_frames_tooltip"), "Main-loop passes a second (lane steps in brackets) against frames rendered a second. Rendered frames above the passes repeat a game update; passes above the frames are updates no frame showed."),
		std::format("{:.0f} / {:.0f}", r.mainPassesPerS, r.rendersPerS),  // i18n-ignore: numbers
		i18n->Format(TKEY("lane_steps"), { { "steps", std::format("{:.0f}", r.laneStepsPerS) } }, "({steps} lane steps)"));
	ImGui::EndTable();
}

/** @brief A history as a line graph from zero to a_top, with a_text over it. */
static void PlotHistory(const char* a_id, const ImVec4& a_color, const CircularBuffer<float>& a_history, const std::string& a_text, float a_top, float a_width, float a_textSize)
{
	const auto data = a_history.GetData();
	ImGui::PushStyleColor(ImGuiCol_PlotLines, a_color);
	ImGui::PlotLines(a_id, data.data(), static_cast<int>(data.size()), static_cast<int>(a_history.GetHeadIdx()), a_text.c_str(), 0.0f, a_top,
		ImVec2(a_width, 50.0f * Util::GetUIScale() * a_textSize));
	ImGui::PopStyleColor();
}

void PerformanceOverlay::DrawUpdateGraph(float a_width)
{
	auto* i18n = I18n::GetSingleton();
	const auto text = i18n->Format(TKEY("update_graph"),
		{ { "rate", std::format("{:.0f}", state.avgUpdates) }, { "low", std::format("{:.0f}", state.low1PctUpdates) },
			{ "ms", std::format("{:.1f}", state.avgUpdates > 0.0f ? 1000.0f / state.avgUpdates : 0.0f) } },
		"Updates   {rate}/s   {low} (1%L)   {ms} ms");
	PlotHistory("##updatetime", ImVec4(1.0f, 0.6f, 0.1f, 1.0f), state.updateTimeHistory, text, state.updateGraphMax, a_width, settings.TextSize);
}

void PerformanceOverlay::DrawInputGraph(float a_width)
{
	auto* i18n = I18n::GetSingleton();
	const auto& r = state.readout;
	std::string text = i18n->Format(TKEY("input_graph"), { { "rate", std::format("{:.0f}", r.mousePerS) } }, "Mouse input   {rate}/s");
	if (r.padPerS > 0.0f)
		text += i18n->Format(TKEY("input_graph_pad"), { { "rate", std::format("{:.0f}", r.padPerS) } }, "   pad {rate}/s");
	PlotHistory("##inputrate", ImVec4(0.8f, 0.4f, 1.0f, 1.0f), state.inputRateHistory, text, state.inputGraphMax, a_width, settings.TextSize);
}

// ============================================================================
// TABLE BUILDING AND RENDERING FUNCTIONS
// ============================================================================

// Private helper for table rendering
void PerformanceOverlay::DrawDrawCallsTable(const std::vector<DrawCallRow>& mainRows, const std::vector<DrawCallRow>& summaryRows)
{
	auto* menu = Menu::GetSingleton();
	const auto& theme = menu->GetTheme();

	// Build legends and column configurations
	auto legends = BuildDrawCallLegends(theme);
	auto columns = BuildDrawCallTableColumns(theme, legends);

	// Build sorters
	std::vector<std::function<bool(const DrawCallRow&, const DrawCallRow&, bool)>> sorters;
	for (const auto& col : columns) sorters.push_back(col.sortFunc);

	// Create non-const copies for the table function
	std::vector<DrawCallRow> mainRowsCopy = mainRows;
	std::vector<DrawCallRow> summaryRowsCopy = summaryRows;

	// Render the table
	Util::ShowSortedStringTableCustom<DrawCallRow>(
		"DrawCallOverlayTable",
		[&columns]() { std::vector<std::string> h; for (const auto& c : columns) h.push_back(c.header); return h; }(),
		mainRowsCopy,
		0,     // Default sort column (the label)
		true,  // Default ascending
		sorters,
		[&columns](int, int colIdx, const DrawCallRow& row) { columns[colIdx].cellRender(row, colIdx); },
		summaryRowsCopy,
		ImVec2(0.0f, 0.0f),
		ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX);
}

DrawCallLegends PerformanceOverlay::BuildDrawCallLegends(const Menu::ThemeSettings& theme) const
{
	DrawCallLegends legends;

	legends.shaderType = {
		T(TKEY("view"), "View"),
		{ { T(TKEY("view_tooltip"), "The view of the scene the draws belong to. Draws outside the scene (sky, interface, full-screen passes) aren't counted.\nThe pass breakdown shows what each pass costs."), theme.Palette.Text } }
	};

	legends.drawCalls = {
		T(TKEY("draw_calls"), "Draw Calls"),
		{ { T(TKEY("scene_draws_tooltip"), "Scene draws in the last finished frame."), theme.Palette.Text } }
	};

	legends.frameTime = {
		"Frame Time (%)",
		{ { "Performance Color Legend (ms):", theme.Palette.Text },
			{ "  <= 2 ms", theme.StatusPalette.SuccessColor },
			{ "  > 2 ms and <= 5 ms", theme.StatusPalette.Warning },
			{ "  > 5 ms", theme.StatusPalette.Error } }
	};

	return legends;
}

std::vector<ColumnConfig> PerformanceOverlay::BuildDrawCallTableColumns(const Menu::ThemeSettings& theme, const DrawCallLegends& legends)
{
	// Build column configurations
	std::vector<ColumnConfig> columns = {
		{ legends.shaderType.header,
			[](const DrawCallRow& row, int) {
				ImGui::TextUnformatted(row.label.c_str());
				if (!row.tooltip.empty() && ImGui::IsItemHovered())
					Util::HoverTip(row.tooltip.c_str());
			},
			[](const DrawCallRow& a, const DrawCallRow& b, bool asc) { return asc ? (a.label < b.label) : (a.label > b.label); },
			[legends]() {
				if (ImGui::IsItemHovered()) {
					if (auto _tt = Util::HoverTooltipWrapper()) {
						Util::DrawColoredMultiLineTooltip(legends.shaderType.tooltip);
					}
				}
			} },
		{ legends.drawCalls.header,
			[](const DrawCallRow& row, int) {
				if (row.drawCalls == kDrawCallsNotApplicable) {
					ImGui::TextDisabled("-");
				} else {
					ImGui::Text("%d", row.drawCalls);
				}
			},
			[](const DrawCallRow& a, const DrawCallRow& b, bool asc) { return asc ? (a.drawCalls < b.drawCalls) : (a.drawCalls > b.drawCalls); },
			[legends]() {
				if (ImGui::IsItemHovered()) {
					if (auto _tt = Util::HoverTooltipWrapper()) {
						Util::DrawColoredMultiLineTooltip(legends.drawCalls.tooltip);
					}
				}
			} }
	};

	columns.push_back(ColumnConfig{
		legends.frameTime.header,
		MakeMetricColumn(theme, [](const DrawCallRow& row) { return row.shaderType < 0 ? std::optional(row.frameTime) : std::nullopt; }, [](const auto& theme, float value, const DrawCallRow& row) {
			if (magic_enum::enum_cast<SpecialShaderType>(row.shaderType).has_value()) {
				return theme.Palette.Text;
			}
			return Util::GetThresholdColor(value, PerformanceOverlay::Settings::kFrameTimeGoodThreshold, PerformanceOverlay::Settings::kFrameTimeWarningThreshold, theme.StatusPalette.SuccessColor, theme.StatusPalette.Warning, theme.StatusPalette.Error); }, [](float /*value*/, const DrawCallRow& row) { return Util::FormatMilliseconds(row.frameTime) + " (" + Util::FormatPercent(row.percent) + ")"; }, legends.frameTime.tooltip), [](const DrawCallRow& a, const DrawCallRow& b, bool asc) { return asc ? (a.percent < b.percent) : (a.percent > b.percent); }, [legends]() {
			 if (ImGui::IsItemHovered()) {
				 if (auto _tt = Util::HoverTooltipWrapper()) {
					 Util::DrawColoredMultiLineTooltip(legends.frameTime.tooltip);
				 }
			 } } });

	return columns;
}

std::pair<std::vector<DrawCallRow>, std::vector<DrawCallRow>> PerformanceOverlay::BuildDrawCallRows(bool a_timePasses, float a_frameTimeMs) const
{
	const auto counts = DrawcallLimitFix::GetDrawCounts();
	std::vector<DrawCallRow> viewRows;
	const auto view = [&](const char* a_label, const char* a_tooltip, std::optional<std::uint32_t> a_draws) {
		if (!a_draws || *a_draws)
			viewRows.push_back({ .label = a_label, .shaderType = static_cast<int>(viewRows.size()), .drawCalls = a_draws ? static_cast<int>(*a_draws) : kDrawCallsNotApplicable, .tooltip = a_tooltip });
	};
	view(T(TKEY("draws_main"), "Main view:"), T(TKEY("draws_main_tooltip"), "Solid objects, terrain and grass, in depth and colour.\nWith the GPU-driven pipeline this is a sample taken every second or two."), counts.main);
	view(T(TKEY("draws_decals"), "Decals:"), T(TKEY("draws_decals_tooltip"), "Decals on the main view's surfaces."), counts.decals);
	view(T(TKEY("draws_forward"), "Transparent:"), T(TKEY("draws_forward_tooltip"), "Blended objects, effects and particles."), counts.forward);
	view(T(TKEY("draws_refraction"), "Refraction:"), T(TKEY("draws_refraction_tooltip"), "Objects that bend what is behind them."), counts.refraction);
	view(T(TKEY("draws_water"), "Water:"), T(TKEY("draws_water_tooltip"), "Water surfaces."), counts.water);
	const auto* gpuTooltip = T(TKEY("draws_gpu_tooltip"), "The GPU picks these draws, and their number is not read back.");
	view(T(TKEY("draws_sun"), "Sun shadows:"), counts.sunShadows ? T(TKEY("draws_sun_tooltip"), "Shadow casters, over all cascades.") : gpuTooltip, counts.sunShadows);
	view(T(TKEY("draws_local_shadows"), "Light shadows:"), counts.localShadows ? T(TKEY("draws_local_shadows_tooltip"), "Shadow casters of spot and point lights.") : gpuTooltip, counts.localShadows);
	view(T(TKEY("draws_other_views"), "Other views:"), counts.otherViews ? T(TKEY("draws_other_views_tooltip"), "Sky and rain occlusion, reflections and the features' own cameras.") : gpuTooltip, counts.otherViews);

	const auto summary = [&](SpecialShaderType a_type, float a_time) {
		const auto text = SummaryTextOf(a_type);
		return DrawCallRow{ .label = text.label, .shaderType = magic_enum::enum_integer(a_type), .frameTime = a_time, .percent = Util::CalculatePercentage(a_time, a_frameTimeMs), .tooltip = text.tooltip };
	};
	std::vector<DrawCallRow> summaryRows;
	if (a_timePasses) {
		globals::profiler->KeepActive();
		summaryRows.push_back(summary(SpecialShaderType::CSPasses, globals::profiler->GetTotalTimeMs()));
	}
	summaryRows.push_back(summary(SpecialShaderType::Total, a_frameTimeMs));
	summaryRows.back().drawCalls = static_cast<int>(counts.Total());
	return { viewRows, summaryRows };
}

// ============================================================================
// PERFORMANCE OVERLAY STATE MANAGEMENT
// ============================================================================

/** @brief CS_FRAME_RATE_LOG: a line every five seconds with the mean rates since the last one. */
static void LogFrameRate(std::span<const float> a_presents, float a_seconds)
{
	static const bool on = Switches::On("CS_FRAME_RATE_LOG");
	if (!on)
		return;
	static float seconds = 0.0f, presentMs = 0.0f, longestMs = 0.0f;
	static std::uint32_t presents = 0;
	static std::uint64_t snapshot = Snapshot::CurrentId();
	seconds += a_seconds;
	for (const float interval : a_presents) {
		presentMs += interval;
		longestMs = (std::max)(longestMs, interval);
		++presents;
	}
	if (seconds < 5.0f || presents == 0)
		return;
	const float meanMs = presentMs / static_cast<float>(presents);
	// One id an update, so this counts the dropped ones too.
	const std::uint64_t now = Snapshot::CurrentId();
	const auto updates = static_cast<float>(now - std::exchange(snapshot, now)) / seconds;
	const auto& upscaling = globals::features::upscaling;
	logger::info("[Perf] rendered {:.1f} fps ({:.2f} ms), longest {:.2f} ms | game {:.1f} updates/s | fg={} mult={}", Util::CalcFPS(meanMs), meanMs, longestMs, updates,
		!upscaling.IsFrameGenerationActive()                               ? "off" :
		upscaling.GetFrameGenMethod() == Upscaling::FrameGenMethod::kDLSSG ? "DLSS-G" :
																			 "FSR-FG",
		Streamline::GetSingleton()->GetFrameGenerationMultiplier());
	seconds = presentMs = longestMs = 0.0f;
	presents = 0;
}

void PerformanceOverlay::UpdateMetrics()
{
	static uint32_t s_lastMetricFrame = UINT32_MAX;
	const uint32_t metricFrame = globals::state ? globals::state->frameCount : 0u;
	if (s_lastMetricFrame == metricFrame)
		return;
	s_lastMetricFrame = metricFrame;

	const bool wasFrameGenerationActive = state.isFrameGenerationActive;
	state.isFrameGenerationActive = globals::features::upscaling.IsFrameGenerationActive();
	// Each frame generation session starts its post-FG graph empty rather than with an earlier session's frames
	if (state.isFrameGenerationActive && !wasFrameGenerationActive)
		state.postFGFrameTimeHistory.Clear();

	// Sync frame history buffer size with user settings
	settings.FrameHistorySize = std::clamp(
		settings.FrameHistorySize,
		settings.kMinFrameHistorySize,
		settings.kMaxFrameHistorySize);
	state.frameTimeHistory.Resize(settings.FrameHistorySize);
	state.postFGFrameTimeHistory.Resize(settings.FrameHistorySize);
	state.updateTimeHistory.Resize(settings.FrameHistorySize);
	state.inputRateHistory.Resize(settings.FrameHistorySize);

	// Stamped on the submission thread, where each frame is handed to the swap chain. This thread's loop can run unevenly while the
	// presents stay even, and the reverse.
	FrameTiming::RegisterThread(FrameTiming::Thread::Render);

	// The first update has no earlier frame to measure from.
	if (state.frequency == 0) {
		REX::W32::QueryPerformanceFrequency(&state.frequency);
		REX::W32::QueryPerformanceCounter(&state.lastFrameCounter);
		QueryPerformanceFrequency(&state.overlayTimingFrequency);
		QueryPerformanceCounter(&state.lastUpdateTime);
		return;
	}

	REX::W32::QueryPerformanceCounter(&state.currentFrameCounter);
	const int64_t elapsedCounter = state.currentFrameCounter - state.lastFrameCounter;
	state.lastFrameCounter = state.currentFrameCounter;
	std::array<float, 64> intervals{};
	std::size_t intervalCount = FrameTiming::TakePresentIntervals(intervals);
	if (intervalCount == 0 && !FrameTiming::Stamping()) {
		// Nothing stamps presents yet: this thread's own interval.
		intervals[0] = Util::CalcFrameTime(elapsedCounter, state.frequency);
		intervalCount = 1;
	}
	if (intervalCount > 0) {
		state.frameTimeMs = intervals[intervalCount - 1];
		state.fps = Util::CalcFPS(state.frameTimeMs);
	}

	// Calculate smooth values for display using the user-defined update interval
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	float deltaTime = (now.QuadPart - state.lastUpdateTime.QuadPart) /
	                  static_cast<float>(state.overlayTimingFrequency.QuadPart);
	state.lastUpdateTime = now;

	// Raw Input reports only while the mouse moves, so a still mouse reads 0.
	Input::Thread::Stats input;
	if (Input::Thread::Running()) {
		input = Input::Thread::GetStats();
		const std::uint64_t mouse = input.reports + input.fallbackReads;
		if (state.inputSeen && deltaTime > 0.0f)
			state.inputRateHistory.Push(static_cast<float>(static_cast<double>(mouse - state.lastMouseEvents) / deltaTime));
		state.lastMouseEvents = mouse;
		state.lastPadPolls = input.padPolls;
		state.inputSeen = true;
	}

	for (std::size_t i = 0; i < intervalCount; ++i) {
		const float interval = intervals[i];
		state.frameTimeHistory.Push(interval);
		state.window.presentMs += interval;
		++state.window.presents;
		state.window.maxPresentMs = (std::max)(state.window.maxPresentMs, interval);
	}
	++state.window.renders;
	state.window.waitMs += FrameTiming::TakeWaitMs();

	// The graphs' tops are only drawn with the overlay.
	const bool visible = IsOverlayVisible();
	if (visible)
		state.smoothedMaxFrameTime = GraphTop(state.frameTimeHistory.GetData(), state.smoothedMaxFrameTime, kDefaultFrameTimeMs, Settings::kGraphMinSpread, Settings::kGraphMaxRangeMs);

	if (visible && state.inputSeen)
		state.inputGraphMax = GraphTop(state.inputRateHistory.GetData(), state.inputGraphMax, Settings::kInputGraphMinRange, Settings::kInputGraphMinRange, 1.0e5f);

	// Every main-loop pass's interval goes into the history.
	{
		std::array<float, 64> updates{};
		const std::size_t count = FrameTiming::TakeUpdateIntervals(updates);
		for (std::size_t i = 0; i < count; ++i)
			state.updateTimeHistory.Push(updates[i]);
		if (visible)
			state.updateGraphMax = GraphTop(state.updateTimeHistory.GetData(), state.updateGraphMax, kDefaultFrameTimeMs, Settings::kGraphMinSpread, Settings::kUpdateGraphMaxRangeMs);
	}

	if (state.isFrameGenerationActive) {
		// The FSR-FG swapchain's own counter of presented frames gives the true rate. The multiplier reads 1 on any present without a
		// prepared frame, which is common with FSR-FG, so its rate would flicker. The counter is never reset, so after a switch to DLSS-G
		// it holds a stale value: choose by who owns present, not by whether it reads zero.
		auto* streamline = Streamline::GetSingleton();
		const bool fsrOwnsPresent = streamline->IsFSRFGPresentOwner();
		const uint64_t presented = fsrOwnsPresent ? streamline->GetTotalPresentedFrames() : 0u;
		double presents = 0.0;  // this frame's share of the readouts' window
		const auto useMultiplier = [&] {
			const float multiplier = static_cast<float>(std::max(streamline->GetFrameGenerationMultiplier(), 2u));
			state.postFGFrameTimeMs = state.frameTimeMs / multiplier;
			state.postFGFps = state.fps * multiplier;
			presents = static_cast<double>(intervalCount) * multiplier;
		};
		if (fsrOwnsPresent) {
			// The counter stays at zero until sl.fsr_g's present loop publishes it, and stands still while the game is paused or a menu is
			// up. Per frame, not averaged, so the True graph compares with the Render graph.
			if (deltaTime > 0.0f) {
				const uint64_t deltaPresented =
					(state.lastPresentedFrames != 0 && presented > state.lastPresentedFrames) ? presented - state.lastPresentedFrames : 0u;
				if (deltaPresented > 0u) {
					state.postFGFrameTimeMs = (deltaTime * 1000.0f) / static_cast<float>(deltaPresented);
					state.postFGFps = state.postFGFrameTimeMs > 0.0f ? 1000.0f / state.postFGFrameTimeMs : 0.0f;
					state.presentedStalledSeconds = 0.0f;
					presents = static_cast<double>(deltaPresented);
				} else if (state.postFGFrameTimeMs <= 0.0f ||
						   (state.presentedStalledSeconds += deltaTime) > 0.5f) {
					// Not published yet, or frozen by a swapchain recreate (a vsync toggle, an FG method switch).
					useMultiplier();
				}
			}
		} else {
			// DLSS-G publishes no such counter.
			useMultiplier();
		}
		state.window.postFGMs += deltaTime * 1000.0;
		state.window.postFGPresents += presents;
		state.lastPresentedFrames = presented;
		if (state.postFGFrameTimeMs > 0.0f)
			state.postFGFrameTimeHistory.Push(state.postFGFrameTimeMs);
	} else {
		state.postFGFrameTimeMs = 0.0f;
		state.postFGFps = 0.0f;
		state.lastPresentedFrames = 0;
	}

	LogFrameRate(std::span(intervals).first(intervalCount), deltaTime);

	// The readouts are means over the update interval: a single sampled frame would jump in an uneven stream.
	state.updateTimer += deltaTime;
	if (state.updateTimer >= settings.UpdateInterval) {
		auto& w = state.window;
		auto& r = state.readout;
		const double seconds = state.updateTimer;
		const double wallMs = seconds * 1000.0;
		const auto passes = FrameTiming::Passes();
		const std::uint64_t snapshot = Snapshot::CurrentId();
		const double renderCpu = FrameTiming::ThreadCpuMs(FrameTiming::Thread::Render);
		const double mainCpu = FrameTiming::ThreadCpuMs(FrameTiming::Thread::Main);
		const double submitCpu = FrameTiming::ThreadCpuMs(FrameTiming::Thread::Submit);
		if (w.started && seconds > 0.0) {
			r.presentMs = w.presents ? static_cast<float>(w.presentMs / w.presents) : 0.0f;
			r.maxPresentMs = w.maxPresentMs;
			r.presentsPerS = static_cast<float>(w.presents / seconds);
			r.rendersPerS = static_cast<float>(w.renders / seconds);
			const double frames = (std::max)(1u, w.renders);
			r.renderCpuMs = static_cast<float>((renderCpu - w.renderCpuMs) / frames);
			r.renderBusy = static_cast<float>((renderCpu - w.renderCpuMs) / wallMs);
			r.waitMs = static_cast<float>(w.waitMs / frames);
			r.submitCpuMs = submitCpu > 0.0 ? static_cast<float>((submitCpu - w.submitCpuMs) / frames) : 0.0f;
			r.submitBusy = submitCpu > 0.0 ? static_cast<float>((submitCpu - w.submitCpuMs) / wallMs) : 0.0f;
			// Without the lane, one game update per snapshot.
			const double mainPasses = passes.passes > w.passes ? static_cast<double>(passes.passes - w.passes) :
			                                                     static_cast<double>(snapshot - w.snapshot);
			r.mainPassesPerS = static_cast<float>(mainPasses / seconds);
			r.laneStepsPerS = static_cast<float>(static_cast<double>(passes.laneSteps - w.laneSteps) / seconds);
			r.mainCpuMs = mainCpu > 0.0 && mainPasses > 0.0 ? static_cast<float>((mainCpu - w.mainCpuMs) / mainPasses) : 0.0f;
			r.mainBusy = mainCpu > 0.0 ? static_cast<float>((mainCpu - w.mainCpuMs) / wallMs) : 0.0f;
			r.rendersOnMain = FrameTiming::SameThread(FrameTiming::Thread::Main, FrameTiming::Thread::Render);
			r.mousePerS = state.inputSeen ? static_cast<float>(static_cast<double>(state.lastMouseEvents - w.mouseEvents) / seconds) : 0.0f;
			r.padPerS = state.inputSeen && input.padConnected ? static_cast<float>(static_cast<double>(state.lastPadPolls - w.padPolls) / seconds) : 0.0f;
			if (r.presentMs > 0.0f) {
				state.smoothFrameTimeMs = r.presentMs;
				state.smoothFps = 1000.0f / r.presentMs;
			}
		}
		state.postFGSmoothFrameTimeMs = w.postFGPresents > 0.0 ? static_cast<float>(w.postFGMs / w.postFGPresents) : 0.0f;
		state.postFGSmoothFps = state.postFGSmoothFrameTimeMs > 0.0f ? 1000.0f / state.postFGSmoothFrameTimeMs : 0.0f;
		w = {};
		w.started = true;
		w.renderCpuMs = renderCpu;
		w.mainCpuMs = mainCpu;
		w.submitCpuMs = submitCpu;
		w.passes = passes.passes;
		w.laneSteps = passes.laneSteps;
		w.snapshot = snapshot;
		w.mouseEvents = state.lastMouseEvents;
		w.padPolls = state.lastPadPolls;

		// The 1% low is the mean of the worst one percent of intervals as a frame rate, so a few long frames show as a number.
		const auto summarise = [](std::span<const float> a_hist, float& a_avgFps, float& a_lowFps, float& a_minMs, float& a_maxMs) {
			std::vector<float> v;
			v.reserve(a_hist.size());
			for (float s : a_hist)
				if (s > 0.0f)
					v.push_back(s);
			if (v.empty()) {
				a_avgFps = a_lowFps = a_minMs = a_maxMs = 0.0f;
				return;
			}
			const double mean = std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
			a_avgFps = mean > 0.001 ? static_cast<float>(1000.0 / mean) : 0.0f;
			std::sort(v.begin(), v.end());
			a_minMs = v.front();
			a_maxMs = v.back();
			const size_t worst = std::max<size_t>(1u, v.size() / 100u);
			const double worstMean =
				std::accumulate(v.end() - worst, v.end(), 0.0) / double(worst);
			a_lowFps = worstMean > 0.001 ? static_cast<float>(1000.0 / worstMean) : 0.0f;
		};
		summarise(state.frameTimeHistory.GetData(), state.avgFps, state.low1PctFps, state.windowMinFrameTimeMs, state.windowMaxFrameTimeMs);
		summarise(state.postFGFrameTimeHistory.GetData(), state.postFGAvgFps, state.postFGLow1PctFps, state.postFGWindowMinFrameTimeMs, state.postFGWindowMaxFrameTimeMs);
		float updateMinMs = 0.0f, updateMaxMs = 0.0f;  // not shown
		summarise(state.updateTimeHistory.GetData(), state.avgUpdates, state.low1PctUpdates, updateMinMs, updateMaxMs);

		state.updateTimer = 0.0f;
	}
}
#undef I18N_KEY_PREFIX
