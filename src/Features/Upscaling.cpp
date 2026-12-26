#include "Upscaling.h"
#include "DrawcallLimitFix.h"
#include "RenderGraph/Frame/PostChain.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "../I18n/I18n.h"
#include "Diagnostics/Capture/Helpers.h"
#include "EngineFixes/AutoDynamicResolutionFix.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "HDRDisplay.h"
#include "RenderGraph/Native/NativeInterop.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "ScreenshotFeature.h"
#include "State.h"
#include "Testing/Testing.h"
#include "Upscaling/FrameGenController.h"
#include "Upscaling/FramePresenter.h"
#include "Upscaling/LegacyRenderScale.h"
#include "Upscaling/ORGUpscaling.h"
#include "Upscaling/PresentationRevision.h"
#include "Upscaling/Streamline.h"
#include "Utils/Game.h"
#include "Utils/ImportCallSites.h"
#include "Utils/NativeHooks.h"
#include "Utils/Switches.h"
#include "Utils/UI.h"
#include "Utils/VersionedRelocation.h"
#include <Windows.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>

#include "Features/PostProcessing.h"
#include "FlickerScope/FlickerScope.h"

#define I18N_KEY_PREFIX "feature.upscaling."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Upscaling::Settings,
	upscaleMethod,
	upscaleMethodNoDLSS,
	qualityMode,
	sharpnessFSR,
	sharpnessEnabledDLSS,
	sharpnessDLSS,
	presetDLSS,
	reflexEnabled,
	reflexBoost,
	reflexLowLatencyMode,
	reflexLowLatencyBoost,
	reflexUseMarkersToOptimize,
	reflexUseFPSLimit,
	reflexFPSLimit,
	frameGeneration,
	frameGenMethod,
	frameGenMultiplier,
	dlssgDynamic,
	fgShowOnlyGenerated,
	fgDebugView,
	fgDebugTearLines,
	fgDebugPacingLines,
	hardwareDefaultsApplied,
	vsync,
	frameRateLimitDivisor);

HRESULT WINAPI hk_D3D11CreateDeviceAndSwapChainUpscaling(
	IDXGIAdapter* pAdapter,
	D3D_DRIVER_TYPE,
	HMODULE,
	UINT,
	const D3D_FEATURE_LEVEL*,
	UINT,
	UINT,
	DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
	IDXGISwapChain** ppSwapChain,
	ID3D11Device** ppDevice,
	D3D_FEATURE_LEVEL* pFeatureLevel,
	ID3D11DeviceContext** ppImmediateContext)
{
	RenderGraph::Engine::Native::NoteDeviceCreationCaller(_ReturnAddress());
	DXGI_ADAPTER_DESC adapterDesc;
	pAdapter->GetDesc(&adapterDesc);
	globals::state->SetAdapterDescription(adapterDesc.Description);
	logger::info("[Display] The game creates its device on {}", Util::WStringToString(adapterDesc.Description));

	auto& upscaling = globals::features::upscaling;

	// FLIP_DISCARD requires BufferCount >= 2 and a flip-model-compatible (non-sRGB) format.
	pSwapChainDesc->SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	if (pSwapChainDesc->BufferCount < 2)
		pSwapChainDesc->BufferCount = 2;

	if (globals::features::hdrDisplay.loaded) {
		logger::info("[Upscaling] Upgrading swap chain format from {} to R10G10B10A2_UNORM for HDR", static_cast<int>(pSwapChainDesc->BufferDesc.Format));
		pSwapChainDesc->BufferDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
	} else if (pSwapChainDesc->BufferDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
		pSwapChainDesc->BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	} else if (pSwapChainDesc->BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
		pSwapChainDesc->BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	}

	auto refreshRate = Upscaling::GetRefreshRate(pSwapChainDesc->OutputWindow);
	upscaling.refreshRate = refreshRate;

	upscaling.isWindowed = pSwapChainDesc->Windowed;

	// There is no D3D11 device. Hooks.cpp leaves device creation to this hook while Upscaling is loaded, so the native
	// device and swap chain are made here as they are there.
	if (globals::features::hdrDisplay.loaded)
		HDRDisplay::wasExclusiveFullscreen = !pSwapChainDesc->Windowed;
	return RenderGraph::Engine::Native::CreateDeviceAndSwapChain(pAdapter, pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
}

Upscaling::Upscaling()
{
	settings.upscaleMethod.Bind(CS::SettingRegistry::Declare("Upscaling.upscaleMethod"));
	settings.upscaleMethodNoDLSS.Bind(CS::SettingRegistry::Declare("Upscaling.upscaleMethodNoDLSS"));
	settings.qualityMode.Bind(CS::SettingRegistry::Declare("Upscaling.qualityMode"));
	settings.sharpnessEnabledDLSS.Bind(CS::SettingRegistry::Declare("Upscaling.sharpnessEnabledDLSS"));
	settings.frameGeneration.Bind(CS::SettingRegistry::Declare("Upscaling.frameGeneration"));
	settings.frameGenMethod.Bind(CS::SettingRegistry::Declare("Upscaling.frameGenMethod"));
	settings.frameGenMultiplier.Bind(CS::SettingRegistry::Declare("Upscaling.frameGenMultiplier"));
}

namespace
{
	/** @brief Whether the frame takes its upscaling values from the adopted frame revision: the render graph runs revisions. */
	bool FollowsRevisions()
	{
		return RenderGraph::Frame::Driver::Installed() && RenderGraphRuntime::Get().IsActive();
	}
}

static bool DrawStepper(const char* a_label, int* a_index, const std::vector<const char*>& a_options, bool a_disabled = false)
{
	const int count = static_cast<int>(a_options.size());
	if (count == 0)
		return false;
	*a_index = std::clamp(*a_index, 0, count - 1);

	ImGui::BeginDisabled(a_disabled);
	const bool changed = ImGui::SliderInt(a_label, a_index, 0, count - 1, a_options[*a_index], ImGuiSliderFlags_NoInput);
	*a_index = std::clamp(*a_index, 0, count - 1);
	ImGui::EndDisabled();
	return changed;
}

static bool DrawToggleStepper(const char* a_label, bool* a_value, bool a_disabled = false)
{
	const std::vector<const char*> onOff = { "Off", "On" };
	int idx = *a_value ? 1 : 0;
	if (DrawStepper(a_label, &idx, onOff, a_disabled)) {
		*a_value = (idx == 1);
		return true;
	}
	return false;
}

void Upscaling::DrawSettings()
{
	auto* streamline = Streamline::GetSingleton();
	const bool dlssAvailable = streamline->IsDLSSSupported();
	const bool xessAvailable = streamline->IsXeSSSupported();

	const bool dlssgAvailable = streamline->IsDLSSGSupported();
	const bool fsrfgAvailable = streamline->IsFSRFGSupported();
	const bool reflexAvailable = streamline->IsReflexSupported();

	auto selectUpscaler = [&](UpscaleMethod a_m) {
		settings.upscaleMethod = (uint)a_m;
		if (a_m != UpscaleMethod::kDLSS)
			settings.upscaleMethodNoDLSS = (uint)a_m;
	};

	ImGui::SeparatorText(T(TKEY("display_header"), "Display"));
	{
		// SL-VSYNC-011, as the Streamline sample does it: DLSS-G reports whether vsync is usable
		// while generating, and the toggle is disabled and shown as off only when it says no --
		// rather than assuming DLSS-G always precludes it.
		const bool vsyncForcedOff = IsFrameGenerationActive() && GetFrameGenMethod() == FrameGenMethod::kDLSSG &&
		                            !Streamline::GetSingleton()->IsDLSSGVsyncSupported();
		if (vsyncForcedOff) {
			bool effectiveVsync = false;
			DrawToggleStepper(T(TKEY("vsync"), "Vertical Synchronisation"), &effectiveVsync, /*disabled=*/true);
			ImGui::SameLine();
			ImGui::TextDisabled("%s", T(TKEY("vsync_dlssg"), "(forced off by DLSS-G)"));
		} else {
			DrawToggleStepper(T(TKEY("vsync"), "Vertical Synchronisation"), &settings.vsync);
		}

		const int refresh = GetMonitorRefreshRate();
		const std::vector<int> divisorOptions = FrameRateDivisorOptions(refresh);

		std::vector<std::string> fpsStrings;
		for (int d : divisorOptions)
			fpsStrings.push_back(d == 0 ?
			                         std::string(T(TKEY("frame_rate_unlocked"), "Unlocked (variable)")) :
			                         std::format("{} FPS", refresh / d));
		std::vector<const char*> fpsLabels;
		for (auto& s : fpsStrings)
			fpsLabels.push_back(s.c_str());

		const int maxSel = static_cast<int>(divisorOptions.size()) - 1;
		const int effective = ResolveFrameRateDivisor(settings.frameRateLimitDivisor, refresh);
		int sel = 0;
		for (int i = 0; i <= maxSel; ++i) {
			if (divisorOptions[i] == effective)
				sel = i;
		}
		DrawStepper(T(TKEY("frame_rate"), "Frame Rate"), &sel, fpsLabels);
		settings.frameRateLimitDivisor = divisorOptions[std::clamp(sel, 0, maxSel)];
	}

	ImGui::SeparatorText(T(TKEY("upscaling_header"), "Upscaling"));
	{
		std::vector<const char*>   techLabels = { "Off", T(TKEY("method_taa"), "TAA"), "FSR" };
		std::vector<UpscaleMethod> techMethods = { UpscaleMethod::kNONE, UpscaleMethod::kTAA, UpscaleMethod::kFSR };
		if (xessAvailable) {
			techLabels.push_back("XeSS");
			techMethods.push_back(UpscaleMethod::kXeSS);
		}
		if (dlssAvailable) {
			techLabels.push_back("DLSS");
			techMethods.push_back(UpscaleMethod::kDLSS);
		}

		// What runs, which is another method than the saved one where this GPU cannot run that.
		const UpscaleMethod running = GetUpscaleMethod();
		int techIdx = 0;
		for (int i = 0; i < static_cast<int>(techMethods.size()); ++i)
			if (running == techMethods[i])
				techIdx = i;
		if (DrawStepper(T(TKEY("upscaling_technique"), "Upscaling Technique"), &techIdx, techLabels))
			selectUpscaler(techMethods[std::clamp(techIdx, 0, static_cast<int>(techMethods.size()) - 1)]);

		if (streamline->IsUnavailable())
			ImGui::TextDisabled("%s", T(TKEY("sl_unavailable_note"), "Streamline could not be loaded - upscalers and frame generation are unavailable"));
		else if (streamline->IsOtherVendorGPU())
			ImGui::TextWrapped("%s", I18n::GetSingleton()->Format(TKEY("nvidia_only_note"), { { "gpu", streamline->GpuName() } },
				"DLSS, DLSS frame generation and Reflex are not available: they need an NVIDIA graphics card, and the game runs on {gpu}.").c_str());

		const UpscaleMethod cur = GetUpscaleMethod();
		const bool hasPreset = (cur == UpscaleMethod::kFSR || cur == UpscaleMethod::kXeSS || cur == UpscaleMethod::kDLSS);
		if (hasPreset) {
			const std::vector<const char*> presets = {
				T(TKEY("preset_native"), "Native"),
				T(TKEY("preset_quality"), "Quality"),
				T(TKEY("preset_balanced"), "Balanced"),
				T(TKEY("preset_performance"), "Performance"),
				T(TKEY("preset_ultra_performance"), "Ultra Performance"),
			};
			int pIdx = std::clamp((int)settings.qualityMode, 0, 4);
			if (DrawStepper(T(TKEY("upscale_preset"), "Upscale Preset"), &pIdx, presets))
				settings.qualityMode = (uint)std::clamp(pIdx, 0, 4);

			if (cur == UpscaleMethod::kFSR)
				ImGui::SliderFloat(T(TKEY("sharpness"), "Sharpness"), &settings.sharpnessFSR, 0.0f, 1.0f, "%.1f");

			if (cur == UpscaleMethod::kDLSS) {
				bool sharpen = settings.sharpnessEnabledDLSS;
				if (DrawToggleStepper(T(TKEY("enable_sharpening"), "Enable Sharpening"), &sharpen))
					settings.sharpnessEnabledDLSS = sharpen;
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::Text("%s", T(TKEY("enable_sharpening_tooltip"),
										  "Applies RCAS sharpening to the DLSS output.\n"
										  "Off by default; DLSS already resolves a sharp image."));
				}
				if (settings.sharpnessEnabledDLSS)
					ImGui::SliderFloat(T(TKEY("sharpness"), "Sharpness"), &settings.sharpnessDLSS, 0.0f, 1.0f, "%.1f");

				const std::vector<const char*> models = {
					T(TKEY("dlss_model_preset_default"), "Default"),
					T(TKEY("dlss_model_preset_j"), "Preset J"),
					T(TKEY("dlss_model_preset_k"), "Preset K"),
					T(TKEY("dlss_model_preset_l"), "Preset L"),
					T(TKEY("dlss_model_preset_m"), "Preset M"),
				};
				int model = static_cast<int>(settings.presetDLSS);
				if (DrawStepper(T(TKEY("dlss_model_preset"), "DLSS Model Preset"), &model, models))
					settings.presetDLSS = static_cast<uint>(model);
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::Text("%s", T(TKEY("dlss_model_preset_tooltip"),
										  "Choose which DLSS AI model preset to use.\n"
										  "Each model offers different visual quality, performance, and motion stability.\n"
										  "Set to 'Default' for automatic selection based on your Upscale Preset and hardware."));
				}
			}

			// XeSS reaches its advertised quality only on Intel Arc, where it runs on XMX units.
			// On any other GPU it silently uses the DP4a fallback, which resolves noticeably softer
			// than FSR at the same preset. Users reasonably read that as the upscaler being broken.
			if (cur == UpscaleMethod::kXeSS && !streamline->IsXeSSHardwareAccelerated()) {
				ImGui::TextWrapped("%s", T(TKEY("xess_dp4a_note"),
					"XeSS is running its DP4a fallback: hardware acceleration needs an Intel Arc GPU. "
					"Expect a softer image than FSR at the same preset."));
			}
		}
	}

	ImGui::SeparatorText(T(TKEY("fg_header"), "Frame Generation"));
	{
		std::vector<const char*>    fgLabels = { T(TKEY("fg_method_none"), "None") };
		std::vector<FrameGenMethod> fgMethods = { FrameGenMethod::kFSR };
		if (fsrfgAvailable) {
			fgLabels.push_back(T(TKEY("fg_method_fsr"), "FSR FG"));
			fgMethods.push_back(FrameGenMethod::kFSR);
		}
		if (dlssgAvailable) {
			fgLabels.push_back(T(TKEY("fg_method_dlssg"), "DLSS FG"));
			fgMethods.push_back(FrameGenMethod::kDLSSG);
		}

		int fgSel = 0;
		if (settings.frameGeneration) {
			const FrameGenMethod active = GetFrameGenMethod();
			for (int i = 1; i < static_cast<int>(fgMethods.size()); ++i)
				if (fgMethods[i] == active)
					fgSel = i;
		}
		if (DrawStepper(T(TKEY("fg_method"), "Frame Generation Method"), &fgSel, fgLabels)) {
			settings.frameGeneration = (fgSel != 0);
			if (fgSel != 0)
				settings.frameGenMethod = (uint)fgMethods[std::clamp(fgSel, 0, static_cast<int>(fgMethods.size()) - 1)];
		}

		if (streamline->FSRFGLacksQueues())
			ImGui::TextWrapped("%s", T(TKEY("fg_fsr_queues_note"),
				"FSR frame generation is not available: this graphics driver offers too few graphics queues for it. Upscaling is not affected."));

		if (settings.frameGeneration && GetFrameGenMethod() == FrameGenMethod::kDLSSG && dlssgAvailable) {
			const uint32_t maxFrames = streamline->GetDLSSGMaxFramesToGenerate();
			const uint     maxMultiplier = std::clamp<uint>(maxFrames > 0u ? maxFrames + 1u : 2u, 2u, 6u);
			std::vector<std::string> multStrings = {
				streamline->IsDLSSGDynamicSupported()
					? std::string(T(TKEY("fg_dynamic"), "Dynamic"))
					: std::string(T(TKEY("fg_auto"), "Auto")) };
			for (uint m = 2; m <= maxMultiplier; ++m)
				multStrings.push_back(std::format("{}x", m));
			std::vector<const char*> multStates;
			for (auto& s : multStrings)
				multStates.push_back(s.c_str());

			int multIdx = settings.dlssgDynamic ? 0 :
			              std::clamp((int)settings.frameGenMultiplier - 1, 1, (int)maxMultiplier - 1);
			if (DrawStepper(T(TKEY("fg_multiplier"), "Frame Generation Multiplier"), &multIdx, multStates)) {
				settings.dlssgDynamic = (multIdx == 0);
				if (multIdx >= 1)
					settings.frameGenMultiplier = (uint)(multIdx + 1);
			}
		}
	}

	if (reflexAvailable) {
		ImGui::SeparatorText(T(TKEY("ll_header"), "Low Latency"));
		const std::vector<const char*> reflexStates = { "Off", "On", T(TKEY("reflex_on_boost"), "On + Boost") };
		const bool fgForcesReflex = IsFrameGenerationActive() &&
		                            (GetFrameGenMethod() == FrameGenMethod::kDLSSG || GetFrameGenMethod() == FrameGenMethod::kFSR);
		if (fgForcesReflex) {
			int idx = GetEffectiveReflex() ? (settings.reflexBoost ? 2 : 1) : 0;
			DrawStepper(T(TKEY("nv_reflex"), "NVIDIA Reflex Low Latency"), &idx, reflexStates, /*disabled=*/true);
			ImGui::SameLine();
			ImGui::TextDisabled("%s", GetFrameGenMethod() == FrameGenMethod::kDLSSG ?
			                              T(TKEY("reflex_forced_dlssg"), "(forced on by DLSS-G)") :
			                              T(TKEY("reflex_forced_fsrfg"), "(forced off by FSR frame gen)"));
		} else {
			int idx = settings.reflexEnabled ? (settings.reflexBoost ? 2 : 1) : 0;
			if (DrawStepper(T(TKEY("nv_reflex"), "NVIDIA Reflex Low Latency"), &idx, reflexStates)) {
				settings.reflexEnabled = (idx >= 1);
				settings.reflexBoost = (idx == 2);
			}
		}

		DrawToggleStepper(T(TKEY("use_markers_to_optimize"), "Use Markers To Optimize"), &settings.reflexUseMarkersToOptimize, /*disabled=*/!GetEffectiveReflex());
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(T(TKEY("use_markers_to_optimize_tooltip_1"), "Uses frame markers for tighter Reflex timing."));
			ImGui::TextUnformatted(T(TKEY("use_markers_to_optimize_tooltip_2"), "Try On first; turn Off if it causes stutter on your setup."));
		}

		DrawToggleStepper(T(TKEY("use_fps_limit"), "Use FPS Limit"), &settings.reflexUseFPSLimit);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(T(TKEY("use_fps_limit_tooltip_1"), "Uses Reflex's internal FPS cap for steadier frametimes."));
			ImGui::TextUnformatted(T(TKEY("use_fps_limit_tooltip_2"), "Can lower latency versus uncapped rendering."));
		}
		if (settings.reflexUseFPSLimit)
			ImGui::SliderFloat(T(TKEY("fps_limit"), "FPS Limit"), &settings.reflexFPSLimit, kMinReflexFps, kMaxReflexFps, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	}
}

void Upscaling::SaveSettings(json& o_json)
{
	o_json = settings;
	auto iniSettingCollection = CS_ENGINE_READ(Ini, Other, globals::game::iniPrefSettingCollection);
	if (iniSettingCollection) {
		auto setting = iniSettingCollection->GetSetting("bUseTAA:Display");
		if (setting) {
			iniSettingCollection->WriteSetting(setting);
		}
	}
}

void Upscaling::LoadSettings(json& o_json)
{
	settings = o_json;

	constexpr auto enumCount = 5;
	if (settings.upscaleMethod >= static_cast<uint>(enumCount)) {
		logger::warn("[Upscaling] Loaded upscaleMethod {} out of range, clamping to {}", settings.upscaleMethod.Get(), enumCount - 1);
		settings.upscaleMethod = enumCount - 1;
	}
	if (settings.upscaleMethodNoDLSS >= static_cast<uint>(enumCount) ||
		settings.upscaleMethodNoDLSS == static_cast<uint>(UpscaleMethod::kDLSS))
		settings.upscaleMethodNoDLSS = static_cast<uint>(UpscaleMethod::kFSR);

	constexpr auto fgMethodCount = 2;
	if (settings.frameGenMethod >= static_cast<uint>(fgMethodCount))
		settings.frameGenMethod = static_cast<uint>(FrameGenMethod::kDLSSG);

	if (settings.reflexLowLatencyMode && !settings.reflexEnabled) {
		settings.reflexEnabled = true;
		settings.reflexBoost = settings.reflexLowLatencyBoost;
		settings.reflexLowLatencyMode = false;
		settings.reflexLowLatencyBoost = false;
	}
	if (settings.qualityMode > 4) {
		logger::warn("[Upscaling] Loaded qualityMode {} out of range, clamping to 4 (Ultra Performance)", settings.qualityMode.Get());
		settings.qualityMode = 4;
	}
	const auto unit = [](float a_value) { return std::isfinite(a_value) ? std::clamp(a_value, 0.0f, 1.0f) : 0.0f; };
	settings.sharpnessFSR = unit(settings.sharpnessFSR);
	settings.sharpnessDLSS = unit(settings.sharpnessDLSS);
	settings.reflexFPSLimit = std::isfinite(settings.reflexFPSLimit) ? std::clamp(settings.reflexFPSLimit, kMinReflexFps, kMaxReflexFps) : 60.0f;
	if (settings.presetDLSS > 4) {
		logger::warn("[Upscaling] Loaded presetDLSS {} out of range, using the default", settings.presetDLSS);
		settings.presetDLSS = 0;
	}
	auto iniSettingCollection = CS_ENGINE_READ(Ini, Other, globals::game::iniPrefSettingCollection);
	if (iniSettingCollection) {
		auto setting = iniSettingCollection->GetSetting("bUseTAA:Display");
		if (setting) {
			iniSettingCollection->ReadSetting(setting);
		}
	}
}

void Upscaling::RestoreDefaultSettings()
{
	settings = {};
}

void Upscaling::DataLoaded()
{
	Util::DisableVanillaTAA();

	LegacyRenderScale::DataLoaded();
}

void Upscaling::Load()
{
	SKSE::PatchIAT(hk_D3D11CreateDeviceAndSwapChainUpscaling, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
	// The IAT patch alone does not survive RenderDoc; see RedirectImportCallSites.
	Util::RedirectImportCallSites(::GetModuleHandleW(nullptr), "d3d11.dll", "D3D11CreateDeviceAndSwapChain",
		reinterpret_cast<void*>(&hk_D3D11CreateDeviceAndSwapChainUpscaling));
}

struct BSImageSpace_Init_FXAA
{
	static void thunk()
	{
		func();

		// Force FXAA off after the game initializes its image-space state.
		auto fxaaEnabled = reinterpret_cast<bool*>(REL::RelocationID(513281, 391028).address());
		*fxaaEnabled = false;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

std::string Upscaling::DescribeState() const
{
	static constexpr std::array kNames{ "none", "TAA", "FSR", "DLSS", "XeSS" };
	const auto name = [](auto a_method) { return static_cast<std::size_t>(a_method) < kNames.size() ? kNames[static_cast<std::size_t>(a_method)] : "unknown"; };
	const auto* streamline = Streamline::GetSingleton();
	const auto display = Util::DisplaySize();
	const auto render = Util::RenderSize();
	json j;
	// Chosen in the menu, what the hardware leaves of it, and what the frame runs.
	j["methodSetting"] = name(settings.upscaleMethod.Get());
	j["methodResolved"] = name(GetUpscaleMethod());
	j["methodThisFrame"] = name(FrameUpscaleMethod());
	j["qualityThisFrame"] = FrameQualityMode();
	j["supported"] = { { "resolved", streamline->IsFeatureSupportResolved() }, { "dlss", streamline->IsDLSSSupported() }, { "fsr", streamline->IsFSRSupported() },
		{ "xess", streamline->IsXeSSSupported() } };
	j["suspended"] = IsUpscalerSuspended();
	j["window"] = { { "unusable", IsWindowUnusable() }, { "unfocused", s_windowUnfocused.load() }, { "modifying", s_windowModifying.load() },
		{ "displayOff", s_displayOff.load() } };
	j["frameRendersWorld"] = FrameRendersWorld();
	j["displaySize"] = { display.x, display.y };
	j["renderSize"] = { render.x, render.y };
	j["resolutionScale"] = { resolutionScale.x, resolutionScale.y };
	j["jitter"] = { jitter.x, jitter.y };
	j["targetFrameRate"] = GetTargetFrameRate();
	j["renderedFrameRateLimit"] = GetRenderedFrameRateLimit();
	const auto frame = RenderGraph::Frame::Driver::Current().frame;
	auto& last = j["lastFrames"] = json::array();
	for (std::uint64_t i = std::min<std::uint64_t>(frame, 8); i > 0; --i)
		last.push_back(ORGUpscaling::DescribeFrame(frame - i));
	return j.dump(1);
}

void Upscaling::PostPostLoad()
{
	Diagnostics::Capture::RegisterSnapshot("upscaling.json", Diagnostics::Capture::Thread::Render, Diagnostics::Capture::Moment::StartAndEnd,
		[](std::string_view) { return globals::features::upscaling.DescribeState(); });
	Diagnostics::Capture::RegisterSnapshot("frame-generation.json", Diagnostics::Capture::Thread::Render, Diagnostics::Capture::Moment::StartAndEnd,
		[](std::string_view) { return FrameGen::Controller::GetSingleton()->DescribeState(); });

	// Calculates render resolution and temporal jitter.
	stl::write_thunk_call<Main_UpdateJitter>(Util::VersionedRelocation::RendererBeginJitterCall());
	NativeHooks::Reached<Main_UpdateJitter>();

	// The world's start (precipitation) and full-size face textures, for the render area guest and D3D11 draw the world into.
	LegacyRenderScale::Install();

	// Forces FXAA off.
	stl::detour_thunk<BSImageSpace_Init_FXAA>(REL::RelocationID(98974, 105626));

	logger::info("[Upscaling] Installed hooks");
}

#undef I18N_KEY_PREFIX

Upscaling::UpscaleMethod Upscaling::GetUpscaleMethod() const
{
	auto* streamline = Streamline::GetSingleton();
	auto method = static_cast<UpscaleMethod>(settings.upscaleMethod.Get());
	for (uint32_t fallback = 0; fallback < 3; ++fallback) {
		if (method == UpscaleMethod::kDLSS && !streamline->IsDLSSSupported()) {
			method = static_cast<UpscaleMethod>(settings.upscaleMethodNoDLSS.Get());
			if (method == UpscaleMethod::kDLSS)
				method = UpscaleMethod::kFSR;
			continue;
		}
		if (method == UpscaleMethod::kXeSS && !streamline->IsXeSSSupported()) {
			method = UpscaleMethod::kFSR;
			continue;
		}
		if (method == UpscaleMethod::kFSR && !streamline->IsFSRSupported())
			return UpscaleMethod::kTAA;
		return method;
	}
	return UpscaleMethod::kTAA;
}

void Upscaling::ApplyHardwareDefaults()
{
	static bool applied = false;
	if (applied)
		return;
	applied = true;

	if (settings.hardwareDefaultsApplied)
		return;
	settings.hardwareDefaultsApplied = true;

	auto* sl = Streamline::GetSingleton();

	if (settings.upscaleMethod == (uint)UpscaleMethod::kFSR) {
		if (sl->IsDLSSSupported()) {
			settings.upscaleMethod = (uint)UpscaleMethod::kDLSS;
			settings.upscaleMethodNoDLSS = (uint)UpscaleMethod::kFSR;
			logger::info("[Upscaling] Hardware default: DLSS selected (NVIDIA GPU detected)");
		} else if (sl->IsXeSSHardwareAccelerated()) {
			// XeSS loads on any vendor's card, but runs its matrix-engine path only on Intel's; elsewhere FSR stays.
			settings.upscaleMethod = (uint)UpscaleMethod::kXeSS;
			logger::info("[Upscaling] Hardware default: XeSS selected (Intel GPU detected via Streamline)");
		}
	}

	// The hardware defaults leave Reflex's low-latency mode off. Streamline::Initialize still loads the feature, for frame generation.
}

Upscaling::FrameGenMethod Upscaling::GetFrameGenMethod() const
{
	auto* sl = Streamline::GetSingleton();
	const auto selected = static_cast<FrameGenMethod>(settings.frameGenMethod.Get());
	if (selected == FrameGenMethod::kDLSSG)
		return sl->IsDLSSGSupported() ? FrameGenMethod::kDLSSG : FrameGenMethod::kFSR;
	return sl->IsFSRFGSupported() ? FrameGenMethod::kFSR :
	       sl->IsDLSSGSupported() ? FrameGenMethod::kDLSSG :
	                                FrameGenMethod::kFSR;
}

Upscaling::UpscaleMethod Upscaling::FrameUpscaleMethod() const
{
	if (!FollowsRevisions())
		return GetUpscaleMethod();
	static_assert(static_cast<std::uint32_t>(UpscaleMethod::kXeSS) == static_cast<std::uint32_t>(RenderGraph::Frame::Vars::Upscaler::XeSS));
	// None before the first adoption, so the first frames upscale nothing rather than evaluate into a texture not yet made.
	return static_cast<UpscaleMethod>(RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::UpscaleMethod()));
}

uint Upscaling::FrameQualityMode() const
{
	if (!FollowsRevisions())
		return settings.qualityMode.Get();
	// The quality the adopted render size was derived from (Vars::RenderSize).
	return RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::UpscalerOptionsVar()).qualityMode;
}

bool Upscaling::IsFrameGenerationActive() const
{
	return IsFrameGenerationSelected() && FrameGen::ActivePresenter().Surface().ready;
}

bool Upscaling::IsFrameGenerationSelected() const
{
	if (!loaded || !settings.frameGeneration)
		return false;
	if (!FrameGen::ActivePresenter().Available())
		return false;
	auto fgMethod = GetFrameGenMethod();
	if (fgMethod == FrameGenMethod::kDLSSG)
		return Streamline::GetSingleton()->IsDLSSGSupported();
	return Streamline::GetSingleton()->IsFSRFGSupported();
}

void Upscaling::BeginRenderFrame()
{
	ApplyTestRequests();
	LogFrameGenTestStats();
	auto& hdr = globals::features::hdrDisplay;
	if (hdr.loaded)
		hdr.BeginRenderFrame();

	// The presenter's committed format, for the hudless texture. Written every frame, so only a change is an event. Unknown means
	// no format is committed yet (at startup, and during a colour space change), so the last one stays.
	if (const auto surface = FrameGen::ActivePresenter().Surface(); surface.format != rhi::Format::Unknown) {
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		if (surface.format == rhi::Format::R8G8B8A8_UNorm)
			format = DXGI_FORMAT_R8G8B8A8_UNORM;
		else if (surface.format == rhi::Format::B8G8R8A8_UNorm)
			format = DXGI_FORMAT_B8G8R8A8_UNORM;
		else if (surface.format == rhi::Format::R10G10B10A2_UNorm)
			format = DXGI_FORMAT_R10G10B10A2_UNORM;
		RenderGraph::Frame::Vars::Set(RenderGraph::Frame::Vars::PresenterFormat(), { static_cast<std::uint32_t>(format), surface.hdr10 }, "Upscaling::BeginRenderFrame");
	}
}

ID3D11Texture2D* Upscaling::UpscaledResource() const
{
	return ORGUpscaling::Get().DisplayColour();
}

int32_t GetJitterPhaseCount(int32_t renderWidth, int32_t displayWidth)
{
	const float basePhaseCount = 8.0f;
	const int32_t jitterPhaseCount = int32_t(basePhaseCount * pow((float(displayWidth) / renderWidth), 2.0f));
	return jitterPhaseCount;
}

// Calculates a Halton-sequence value for the given index and base.
static float Halton(int32_t index, int32_t base)
{
	float f = 1.0f, result = 0.0f;

	for (int32_t currentIndex = index; currentIndex > 0;) {
		f /= (float)base;
		result = result + f * (float)(currentIndex % base);
		currentIndex = (uint32_t)(floorf((float)(currentIndex) / (float)(base)));
	}

	return result;
}

void GetJitterOffset(float* outX, float* outY, int32_t index, int32_t phaseCount)
{
	const float x = Halton((index % phaseCount) + 1, 2) - 0.5f;
	const float y = Halton((index % phaseCount) + 1, 3) - 0.5f;

	*outX = x;
	*outY = y;
}

bool Upscaling::FrameRendersWorld()
{
	const auto& frame = RenderGraph::Frame::Driver::Current();
	return frame.kind == RenderGraph::Frame::Kind::World || (frame.kind == RenderGraph::Frame::Kind::FrozenWorld && frame.capture);
}

void Upscaling::ConfigureTAA()
{
	auto upscaleMethod = FrameUpscaleMethod();

	// Force temporal AA on for every method except the explicit no-AA mode.
	Util::SetTemporal(upscaleMethod != UpscaleMethod::kNONE);
}

namespace
{
	// AE 1.7.104's second jitter pair as ConfigureUpscaling found it, which PostDisplay puts back.
	std::array<float, 2> g_jitterCopy{};
}

void Upscaling::ConfigureUpscaling(RE::BSGraphics::State* a_viewport, std::array<float, 2>& a_jitter)
{
	// The frame's method and quality: the adopted revision's, so the render size, the textures and the builds switch together.
	const auto upscaleMethod = FrameUpscaleMethod();
	const uint qualityMode = FrameQualityMode();

	FrameGen::Controller::GetSingleton()->Reconcile();

	projectionPosScaleX = a_viewport->projectionPosScaleX;
	projectionPosScaleY = a_viewport->projectionPosScaleY;
	if (const auto* copy = RenderGraph::Frame::PostChain::JitterCopy(a_viewport))
		g_jitterCopy = { copy[0], copy[1] };

	auto state = globals::state;
	// The full display size: the adopted DisplaySize frame variable.
	const float2 screenSize = Util::DisplaySize();

	auto screenWidth = static_cast<int>(screenSize.x);
	auto screenHeight = static_cast<int>(screenSize.y);
	RenderGraph::Frame::Vars::Extent2D renderSize{ static_cast<std::uint32_t>(screenWidth), static_cast<std::uint32_t>(screenHeight) };

	// With no display size there is no render size or jitter to derive, so such a frame takes the unscaled branch.
	const bool displayKnown = screenWidth > 0 && screenHeight > 0;
	if (displayKnown && (upscaleMethod == UpscaleMethod::kFSR || upscaleMethod == UpscaleMethod::kXeSS || upscaleMethod == UpscaleMethod::kDLSS)) {
		namespace Vars = RenderGraph::Frame::Vars;
		// The adopted render size, which sized the textures this frame binds. Its method and quality are the ones FrameUpscaleMethod
		// and FrameQualityMode return. Before revisions run it is derived the same way from the settings.
		const auto derived = FollowsRevisions() ? Vars::Adopted(Vars::RenderSize()) :
		                                          Vars::RenderSizeFor({ static_cast<std::uint32_t>(screenWidth), static_cast<std::uint32_t>(screenHeight) },
														  { static_cast<Vars::Upscaler>(upscaleMethod), qualityMode });
		auto renderWidth = static_cast<int>((std::max)(derived.width, 1u));
		auto renderHeight = static_cast<int>((std::max)(derived.height, 1u));

		// Report the internal resolution whenever the quality preset actually changes it, so a
		// preset that silently fails to apply is visible without guessing from frame rate.
		{
			static int s_lastW = 0, s_lastH = 0;
			static uint s_lastQuality = UINT_MAX;
			if (s_lastW != renderWidth || s_lastH != renderHeight || s_lastQuality != qualityMode) {
				s_lastW = renderWidth; s_lastH = renderHeight; s_lastQuality = qualityMode;
				logger::info("[Upscaling] internal resolution {}x{} from {}x{} (quality {}, ratio {:.2f}x, method {})",
					renderWidth, renderHeight, screenWidth, screenHeight, qualityMode,
					Vars::UpscaleRatio(qualityMode), static_cast<uint>(upscaleMethod));
			}
		}
		resolutionScale.x = static_cast<float>(renderWidth) / static_cast<float>(screenWidth);
		resolutionScale.y = static_cast<float>(renderHeight) / static_cast<float>(screenHeight);
		renderSize = { static_cast<std::uint32_t>(renderWidth), static_cast<std::uint32_t>(renderHeight) };

		auto phaseCount = GetJitterPhaseCount(renderWidth, screenWidth);

		GetJitterOffset(&jitter.x, &jitter.y, state->frameCount, phaseCount);

		a_jitter[0] = -2.0f * jitter.x / renderWidth;
		a_jitter[1] = 2.0f * jitter.y / renderHeight;
	} else {
		resolutionScale = float2{ 1.0f, 1.0f };

		jitter.x = -a_jitter[0] * screenWidth / 2.0f;

		jitter.y = a_jitter[1] * screenHeight / 2.0f;
	}
	// Native keeps its jitter render-side (the frame camera): game-side picking and culling see an unjittered projection.
	if (!Snapshot::FrameCamera::Owned()) {
		a_viewport->projectionPosScaleX = a_jitter[0];
		a_viewport->projectionPosScaleY = a_jitter[1];
		if (auto* copy = RenderGraph::Frame::PostChain::JitterCopy(a_viewport)) {
			copy[0] = a_jitter[0];
			copy[1] = a_jitter[1];
		}
	}

	LegacyRenderScale::Configure(a_viewport, resolutionScale, { static_cast<float>(renderSize.width), static_cast<float>(renderSize.height) });

	// Written every frame. Only a changed value is an event. The options are the ones the settings choose now, which the next
	// revision carries; that revision derives its method, render size and ratios from them (Vars::RenderSize).
	{
		namespace Vars = RenderGraph::Frame::Vars;
		constexpr std::string_view writer = "Upscaling::ConfigureUpscaling";
		const auto method = static_cast<Vars::Upscaler>(GetUpscaleMethod());
		const bool hdr = globals::features::hdrDisplay.loaded && globals::features::hdrDisplay.IsHDREnabledForFrame();
		Vars::Set(Vars::UpscalerOptionsVar(), { method, settings.qualityMode.Get(), { static_cast<std::uint32_t>(screenWidth), static_cast<std::uint32_t>(screenHeight) }, hdr }, writer);
	}

	static float s_loggedScale = -1.0f;
	static int s_loggedMethod = -1;
	if (std::abs(resolutionScale.x - s_loggedScale) > 0.001f || (int)upscaleMethod != s_loggedMethod) {
		s_loggedScale = resolutionScale.x;
		s_loggedMethod = (int)upscaleMethod;
		logger::debug("[Upscaling] active method={} scale={:.3f} render={}x{} display={}x{}",
			(int)upscaleMethod, resolutionScale.x,
			(int)(screenSize.x * resolutionScale.x), (int)(screenSize.y * resolutionScale.y),
			(int)screenSize.x, (int)screenSize.y);
	}
}

void Upscaling::PostSetupResources()
{
	FrameGen::Controller::GetSingleton()->RequestStartupPresentation();
}

void Upscaling::SetupResources()
{
	ORGUpscaling::Get().Setup();

	// Streamline came up with the native device (NativeDevice's NativeStreamline); its support is the device's adapter's.
	NativeVulkanDeviceInfo vulkan{};
	const bool onVulkan = RenderGraph::Engine::Native::DescribeVulkanDevice(vulkan);
	Streamline::GetSingleton()->SetNativeDevice(onVulkan ? static_cast<void*>(vulkan.instance) : nullptr,
		onVulkan ? reinterpret_cast<void*>(vulkan.getInstanceProcAddr) : nullptr, onVulkan ? static_cast<void*>(vulkan.physicalDevice) : nullptr,
		RenderGraph::Engine::Native::AdapterLuid());
	// Frame generation's plugins load and unload between a replacement's destroy and create.
	FrameGen::ActivePresenter().SetTornDown(&Streamline::CompleteSwapchainTeardown);
	ApplyHardwareDefaults();
}

void UpdateCameraData()
{
	using func_t = decltype(&UpdateCameraData);
	static REL::Relocation<func_t> func{ RELOCATION_ID(75472, 77258) };
	func();
}

void Upscaling::PostDisplay()
{
	// Writes engine state: undoes the jitter and dynamic resolution ConfigureUpscaling wrote.
	auto viewport = CS_ENGINE_READ(GraphicsState, Other, globals::game::graphicsState);

	viewport->projectionPosScaleX = projectionPosScaleX;
	viewport->projectionPosScaleY = projectionPosScaleY;
	if (auto* copy = RenderGraph::Frame::PostChain::JitterCopy(viewport)) {
		copy[0] = g_jitterCopy[0];
		copy[1] = g_jitterCopy[1];
	}

	LegacyRenderScale::ResetEngine(viewport);

	CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->UpdateViewPort(0, 0, 1);
	UpdateCameraData();
	Snapshot::FrameCamera::OnPastUpscale();
	LegacyRenderScale::PastUpscale(true);
	globals::state->RefreshBufferDim();
}

bool Upscaling::IsUpscalingActive() const
{
	auto method = FrameUpscaleMethod();

	if (method != UpscaleMethod::kFSR && method != UpscaleMethod::kXeSS && method != UpscaleMethod::kDLSS) {
		return false;
	}

	return resolutionScale.x < .99f;
}

namespace
{
	/** @brief Logs the first frame of each run of frames that skip the upscaler because their schedule lacks it. Render thread. */
	void NoteEvaluateLag()
	{
		static std::uint64_t s_lastFrame = 0;
		static std::uint32_t s_logged = 0;
		const auto frame = RenderGraph::Frame::Driver::Current().frame;
		if (frame != s_lastFrame + 1 && s_logged < 16) {
			++s_logged;
			logger::info("[Upscaling] frame {}: the schedule has no upscaler passes yet (it just resumed); the dynamic-resolution upsample draws the frame", frame);
		}
		s_lastFrame = frame;
	}
}

void Upscaling::Upscale()
{
	ZoneScoped;

	if (IsWindowMinimized())
		return;

	auto state = globals::state;
	auto renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
	const auto method = FrameUpscaleMethod();
	// The SDK options are this frame's: the adopted quality, the display size and the pre-exposure (Streamline sets them when
	// the evaluate records).
	const uint qualityMode = FrameQualityMode();

	auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];

	{
		state->BeginPerfEvent("Upscaling");
		CS_GPU_ZONE(globals::state->tracyCtx, "Upscaling Dispatch");

		// Engine target fields can be tripwire handles: Streamline takes the wrapped objects.
		using RenderGraph::Engine::Tripwire::Unwrap;
		auto* mainTexture = Unwrap(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture);
		auto* depthTexture = Unwrap(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture);
		auto* motionTexture = Unwrap(motionVector.texture);
		const auto displaySize = Util::DisplaySize();
		const auto renderSize = Util::RenderSize();
		auto result = Streamline::EvaluationResult::kFailed;

		auto* upscaled = UpscaledResource();
		if (upscaled) {
			switch (method) {
			case UpscaleMethod::kFSR:
				result = Streamline::GetSingleton()->EvaluateFSR(
					mainTexture, upscaled, depthTexture, motionTexture,
					(uint32_t)renderSize.x, (uint32_t)renderSize.y,
					(uint32_t)displaySize.x, (uint32_t)displaySize.y,
					qualityMode, settings.sharpnessFSR, jitter.x, jitter.y);
				break;
			case UpscaleMethod::kDLSS:
				result = Streamline::GetSingleton()->EvaluateDLSS(
					mainTexture, upscaled, depthTexture, motionTexture,
					(uint32_t)renderSize.x, (uint32_t)renderSize.y,
					(uint32_t)displaySize.x, (uint32_t)displaySize.y,
					qualityMode, settings.presetDLSS, jitter.x, jitter.y);
				break;
			case UpscaleMethod::kXeSS:
				result = Streamline::GetSingleton()->EvaluateXeSS(
					mainTexture, upscaled, depthTexture, motionTexture,
					(uint32_t)renderSize.x, (uint32_t)renderSize.y,
					(uint32_t)displaySize.x, (uint32_t)displaySize.y,
					qualityMode, settings.sharpnessFSR, jitter.x, jitter.y);
				break;
			default:
				result = Streamline::EvaluationResult::kSkipped;
				break;
			}
		}

		// The evaluate's pass runs at the Upscale anchor, which comes after this point (PerformUpscaling).
		if (result == Streamline::EvaluationResult::kReady) {
			ORGUpscaling::Trace(ORGUpscaling::kTraceEvaluateReady);
			if (ORGUpscaling::Get().NoteEvaluated())
				ORGUpscaling::Trace(ORGUpscaling::kTraceEvaluated);
		}
		// Without an upscaled image the frame shows kMAIN at the render size, its ratios locked after the upscale. Logged, up to a bound.
		if (result != Streamline::EvaluationResult::kReady) {
			static std::atomic<std::uint32_t> s_logged{ 0 };
			if (s_logged.fetch_add(1, std::memory_order_relaxed) < 64)
				logger::warn("[Upscaling] render frame {}: the evaluate (method {}) was {}; kMAIN is not upscaled", Snapshot::Render().frame, static_cast<int>(method),
					result == Streamline::EvaluationResult::kSkipped ? "skipped" : "not made");
		}

		state->EndPerfEvent();
	}
}

void Upscaling::PerformUpscaling()
{
	ZoneScoped;
	CS_GPU_ZONE(globals::state->tracyCtx, "Upscaling");
	Upscale();
	UpscaleDepth();
	// The evaluate queued above, and the display depth.
	ORGUpscaling::Get().RunUpscale();

	LegacyRenderScale::LockEngine();

	UpdateCameraData();
	Snapshot::FrameCamera::OnPastUpscale();
	LegacyRenderScale::PastUpscale(false);
	globals::state->RefreshBufferDim();
}

float2 Upscaling::RenderJitterUv() const
{
	const float2 display = Util::DisplaySize();
	if (!IsUpscalingActive() || display.x <= 0.0f || display.y <= 0.0f)
		return { 0.0f, 0.0f };
	return { jitter.x / (display.x * resolutionScale.x), jitter.y / (display.y * resolutionScale.y) };
}

void Upscaling::UpscaleDepth()
{
	ZoneScoped;
	CS_GPU_ZONE(globals::state->tracyCtx, "Upscaling - Depth");

	if (!IsUpscalingActive()) {
		return;
	}

	const float2 screenSize = Util::DisplaySize();
	if (screenSize.x <= 0.0f || screenSize.y <= 0.0f) {
		return;
	}

	// The display client's depth pass at the Upscale anchor, which PerformUpscaling runs next, samples with this.
	ORGUpscaling::Get().QueueDisplayDepth(jitter);
}

void Upscaling::Main_UpdateJitter::thunk(RE::BSGraphics::State* a_state)
{
	NativeHooks::Fired<Main_UpdateJitter>();
	auto& upscaling = globals::features::upscaling;
	upscaling.BeginRenderFrame();
	auto* streamline = Streamline::GetSingleton();
	streamline->BeginRenderFrame();
	// SimulationEnd once per snapshot (a repeated render has no new simulation), or every render frame when the render thread marks
	// the simulation (Streamline::RenderThreadSimulationMarkers). RenderSubmitStart once per render frame, at the render's start:
	// Reflex counts the GPU work submitted after it as the frame's.
	if (!Upscaling::IsWindowUnusable() && upscaling.GetEffectiveReflex()) {
		static std::uint64_t s_lastSimEndSnapshot = 0;
		static std::uint64_t s_lastSubmitFrame = UINT64_MAX;
		const auto& snapshot = Snapshot::Current();
		const std::uint64_t renderFrame = Snapshot::Render().frame;
		if (s_lastSubmitFrame != renderFrame) {
			s_lastSubmitFrame = renderFrame;
			if (Streamline::RenderThreadSimulationMarkers() || (snapshot && s_lastSimEndSnapshot != snapshot->id)) {
				if (snapshot)
					s_lastSimEndSnapshot = snapshot->id;
				streamline->SetPCLMarker(Streamline::PclMarker::SimulationEnd);
			}
			streamline->SetPCLMarker(Streamline::PclMarker::RenderSubmitStart);
		}
	}
	upscaling.ConfigureTAA();
	std::array<float, 2> jitter{};
	if (RenderGraph::Frame::PostChain::OwnsJitter())
		jitter = RenderGraph::Frame::PostChain::UpdateJitter(a_state);
	else {
		func(a_state);
		jitter = { a_state->projectionPosScaleX, a_state->projectionPosScaleY };
	}
	upscaling.ConfigureUpscaling(a_state, jitter);
	// A frame that does not draw the world is at full size from its start: the frozen background's composite runs before PostDisplay, and
	// with the world's ratios it would sample only the top-left part of the image.
	const bool world = FrameRendersWorld();
	if (static bool s_loggedWorld = false; world && !s_loggedWorld) {
		s_loggedWorld = true;
		AutoDynamicResolutionIniFix::LogEngineState("the first world frame");
	}
	const auto ratios = world ? LegacyRenderScale::ConfiguredRatios() : LegacyRenderScale::Ratios{};
	Snapshot::FrameCamera::BeginRender(jitter, ratios);
	LegacyRenderScale::BeginFrame(ratios);
}

void Upscaling::AroundEndOfFrame(const std::function<void()>& a_effects)
{
	FrameAnchors::Run(FrameAnchors::Anchor::PostProcessing);

	auto& upscaling = globals::features::upscaling;
	auto upscaleMethod = upscaling.FrameUpscaleMethod();

	// Keep markers, tagging and present on the same usable-window frame. The upscaler runs while the window is unfocused: the frame
	// renders at its size, so without it the window would show a frame no pass finished.
	const bool windowUsable = !Upscaling::IsWindowUnusable();

	// A frame whose schedule lacks the upscaler's passes draws as a suspended one: the engine's dynamic-resolution upsample, which
	// every post chain build holds, scales it. Upscaling without them would leave kMAIN at the render size with the ratios locked.
	const bool sdkMethod = upscaleMethod == UpscaleMethod::kFSR || upscaleMethod == UpscaleMethod::kXeSS || upscaleMethod == UpscaleMethod::kDLSS;
	ORGUpscaling::Trace(ORGUpscaling::kTracePostHook | (sdkMethod ? ORGUpscaling::kTraceSdkMethod : 0u) |
						(Upscaling::IsUpscalerSuspended() ? ORGUpscaling::kTraceSuspended : 0u));
	if (!Upscaling::IsUpscalerSuspended() && sdkMethod) {
		if (ORGUpscaling::Get().EvaluateScheduled()) {
			ORGUpscaling::Trace(ORGUpscaling::kTraceEvaluateScheduled | ORGUpscaling::kTracePerformed);
			upscaling.PerformUpscaling();
		} else
			NoteEvaluateLag();
	}
	// A world smaller than the display that the upscaler did not draw this frame: the display pair is sampled from it, and what draws after
	// reads the display size.
	if (ORGUpscaling::Get().RunDisplay()) {
		Snapshot::FrameCamera::OnPastUpscale();
		LegacyRenderScale::PastUpscale(false);
		globals::state->RefreshBufferDim();
	}

	// As the post chain's description (PostChain::Read): a suspended upscaler suspends TAA too, so the end-of-frame effects and the
	// description agree.
	Util::SetTemporal(upscaleMethod == UpscaleMethod::kTAA && !Upscaling::IsUpscalerSuspended());

	a_effects();

	// kFRAMEBUFFER holds the finished scene, before the UI: the render graph's screenshot copy takes it here.
	globals::features::screenshotFeature.SnapshotCleanSceneOnGraph();
#if !defined(CS_RELEASE_PROFILE)
	FlickerScope::OnSceneReady();
#endif

	if (windowUsable && upscaling.IsFrameGenerationActive()) {
		const auto fgMethod = upscaling.GetFrameGenMethod();
		const bool presenterReady = FrameGen::ActivePresenter().Surface().ready;
		const bool fsrReady = fgMethod != FrameGenMethod::kFSR ||
		                      FrameGen::Controller::GetSingleton()->IsFSRPresenterReady();
		if (presenterReady && fsrReady)
			upscaling.PrepareFrameGeneration(upscaling.CaptureHudlessColor());
		else
			Streamline::NoteFrameGenSkip("the presenter is not ready");
	} else if (!windowUsable)
		Streamline::NoteFrameGenSkip("the game window is not the foreground window, or is minimized or being resized");

	Util::SetTemporal(false);
}
