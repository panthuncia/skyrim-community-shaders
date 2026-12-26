#pragma once

#include "Feature.h"
#include "Utils/Setting.h"
#include <array>
#include <atomic>
#include <d3d11_4.h>
#include <functional>
#include <winrt/base.h>

/** @brief Provides temporal upscaling and frame generation. */
struct Upscaling : Feature
{
private:
	static constexpr std::string_view MOD_ID = "156952";

public:
	/** @brief Binds the settings that raise frame revision events. */
	Upscaling();

	// Feature interface
	virtual inline std::string GetName() override { return "Upscaling"; }
	virtual std::string GetDisplayName() override { return T("feature.upscaling.name", "Upscaling"); }
	virtual inline std::string GetShortName() override { return "Upscaling"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline bool IsCore() const override { return false; }
	virtual inline std::string_view GetCategory() const override { return FeatureCategories::kDisplay; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.upscaling.description", "Advanced upscaling technologies for improved performance"),
			{ T("feature.upscaling.key_feature_1", "DLSS (Deep Learning Super Sampling) support"),
				T("feature.upscaling.key_feature_2", "FSR (FidelityFX Super Resolution) support"),
				T("feature.upscaling.key_feature_5", "XeSS (Xe Super Sampling) support"),
				T("feature.upscaling.key_feature_3", "TAA (Temporal Anti-Aliasing) support"),
				T("feature.upscaling.key_feature_4", "FSR 3 and DLSS frame generation support") } };
	};

	float2 jitter = { 0, 0 };

	enum class UpscaleMethod
	{
		kNONE,
		kTAA,
		kFSR,
		kDLSS,
		kXeSS,
	};

	enum class FrameGenMethod
	{
		kFSR,
		kDLSSG,
	};

	struct Settings
	{
		// The method, the quality and frame generation choose textures, clients and the render size: frame revision events.
		CS::Setting<uint> upscaleMethod = (uint)UpscaleMethod::kFSR;
		CS::Setting<uint> upscaleMethodNoDLSS = (uint)UpscaleMethod::kFSR;
		CS::Setting<uint> qualityMode = 1;
		float sharpnessFSR = 0.0f;
		// RCAS after DLSS adds a pass and a display-size texture.
		CS::Setting<bool> sharpnessEnabledDLSS = false;
		float sharpnessDLSS = 0.0f;
		// The DLSS model: 0 the default for the GPU and the quality mode, then presets J, K, L and M.
		uint presetDLSS = 0;
		bool reflexEnabled = false;
		bool reflexBoost = false;
		// Legacy fields kept for JSON backward compatibility.
		bool reflexLowLatencyMode = false;
		bool reflexLowLatencyBoost = false;
		// Reflex paces from its own frame timing, or from the PCL markers with this on.
		bool reflexUseMarkersToOptimize = false;
		// A cap of any rate through Reflex's limiter, beside frameRateLimitDivisor's fractions of the refresh rate.
		bool reflexUseFPSLimit = false;
		float reflexFPSLimit = 60.0f;
		CS::Setting<bool> frameGeneration = false;
		CS::Setting<uint> frameGenMethod = (uint)FrameGenMethod::kDLSSG;
		CS::Setting<uint> frameGenMultiplier = 2;
		bool dlssgDynamic = false;
		bool fgShowOnlyGenerated = false;
		bool fgDebugView = false;
		bool fgDebugTearLines = false;
		bool fgDebugPacingLines = false;
		bool hardwareDefaultsApplied = false;

		bool vsync = false;
		// Zero disables the cap; positive values divide the monitor refresh rate.
		int frameRateLimitDivisor = 0;
	};

	Settings settings;

	struct JitterCB
	{
		float2 jitter;
		float2 pad0;
	};

	// Runtime state
	bool isWindowed = false;

	/** @brief Returns whether the game window is minimized. */
	static bool IsWindowMinimized();

	static void NotifyWindowFocus(bool a_focused);        // WM_ACTIVATEAPP / WM_ACTIVATE
	/**
	 * @brief Any thread (a test run's dclf:fg command): frame generation set as the menu's method stepper sets it. The render
	 * thread writes the settings at the next render frame's start, and a frame revision carries them. 0: off, 1: FSR-FG, 2: DLSS-G.
	 */
	static void RequestFrameGenTest(int a_method);
	/** @brief A test run's upscale method (the "upscale" command: an UpscaleMethod), written as RequestFrameGenTest writes its settings. */
	static void RequestUpscaleTest(int a_method);
	static void NotifyWindowModifying(bool a_modifying);  // WM_ENTERSIZEMOVE / WM_EXITSIZEMOVE
	static void NotifyDisplayState(bool a_on);            // GUID_CONSOLE_DISPLAY_STATE

	/**
	* @brief Returns whether presenting must be suspended: frame generation, the PCL markers and HDR's composite. True while the
	* window is minimized, unfocused (unless CS_UPSCALE_UNFOCUSED=1), or being sized or moved. Once frames begin, this is the
	* answer LatchWindowState took at the current frame's Begin, so every reader in one frame agrees. Before that it reads the
	* window now.
	*/
	static bool IsWindowUnusable();

	/**
	* @brief Returns whether the upscaler and TAA skip this frame: the window is minimized or being sized or moved. Focus does not
	* count. An unfocused window is still on screen, and the frame renders at the upscaler's size, so it needs the upscaler.
	* Latched as IsWindowUnusable is.
	*/
	static bool IsUpscalerSuspended();

	/**
	* @brief Whether the current frame draws the world, so its world renders at the render size and is upscaled. A frame that does
	* not (a menu over the world, the main menu) draws at the display size.
	*/
	static bool FrameRendersWorld();

	/**
	* @brief Reads the window state for the frame that begins now (Renderer::Begin). The frame's description and its upscaler
	* read the same answer, so a focus change mid-frame takes effect at the next Begin.
	*/
	static void LatchWindowState();

	static inline std::atomic<bool> s_windowUnfocused{ false };
	static inline std::atomic<int> s_frameGenTestRequest{ -1 };  // RequestFrameGenTest's, -1: none
	static inline std::atomic<int> s_upscaleTestRequest{ -1 };   // RequestUpscaleTest's, -1: none
	static inline std::atomic<bool> s_windowModifying{ false };
	static inline std::atomic<bool> s_windowUnusableLatched{ false };
	static inline std::atomic<bool> s_upscalerSuspendedLatched{ false };
	static inline std::atomic<bool> s_windowLatched{ false };  // LatchWindowState has run
	static inline std::atomic<bool> s_displayOff{ false };

	// Timing and scaling
	double refreshRate = 0.0;
	float2 resolutionScale = { 1.0f, 1.0f };

	bool IsUpscalingActive() const;

	// Feature interface overrides
	virtual void DrawSettings() override;
	virtual void SaveSettings(json& o_json) override;
	virtual void LoadSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	virtual void DataLoaded() override;

	virtual void Load() override;
	/** @brief What the feature decided and from what, for a diagnostic capture. Render thread. */
	std::string DescribeState() const;
	virtual void PostPostLoad() override;
	virtual void SetupResources() override;
	/** @brief Asks for frame generation's presentation once HDR Display has written the colour space. */
	virtual void PostSetupResources() override;

	/** @brief The method the settings choose, after falling back for missing SDK support. What the next frame revision carries. */
	UpscaleMethod GetUpscaleMethod() const;
	FrameGenMethod GetFrameGenMethod() const;

	/**
	 * @brief Render thread. The method this frame runs: the adopted revision's once revisions run, so it switches in with the
	 * textures and builds made for it. GetUpscaleMethod before that.
	 */
	UpscaleMethod FrameUpscaleMethod() const;
	/** @brief Render thread. The quality mode this frame runs, chosen as FrameUpscaleMethod is. */
	uint FrameQualityMode() const;

	void ApplyHardwareDefaults();

	void ConfigureTAA();
	/** @brief The frame's render size, upscaler jitter and dynamic resolution. a_jitter comes in as the TAA jitter and leaves as the frame's. */
	void ConfigureUpscaling(RE::BSGraphics::State* a_state, std::array<float, 2>& a_jitter);
	void Upscale();
	/** @brief Frame generation is selected and its presenter's surface is ready for this frame's inputs. */
	bool IsFrameGenerationActive() const;
	/** @brief Frame generation is selected and can run, whether or not a presentation replacement is still in flight. */
	bool IsFrameGenerationSelected() const;

	/** @brief Returns the Reflex state required by the active frame generator. */
	[[nodiscard]] bool GetEffectiveReflex() const;

	/** @brief Returns the monitor refresh rate in hertz. */
	/// Lowest frame-rate target the divisor list will offer. A divisor that cannot reach this at
	/// the current refresh rate is clamped in GetFrameRateSettingLimit, so a setting saved against a
	/// faster display cannot silently cap the game.
	static constexpr int kMinTargetFps = 30;

	/// Divisors the settings stepper offers at a given refresh rate, "Unlocked" (0) last.
	static std::vector<int> FrameRateDivisorOptions(int a_refresh);
	/// The divisor actually in force: the saved one if the refresh rate can support it, else the
	/// fallback the stepper shows. Shared by the UI and GetFrameRateSettingLimit so they cannot disagree.
	static int ResolveFrameRateDivisor(int a_saved, int a_refresh);

	[[nodiscard]] int GetMonitorRefreshRate() const;
	/** @brief Tearing preference implied by the frame-rate setting: 1 = tearing, 0 = tear-free. */
	[[nodiscard]] uint32_t GetPresentModePreference() const;
	static constexpr float kMinReflexFps = 20.0f, kMaxReflexFps = 240.0f;
	/** @brief The cap on shown frames, generated ones included: the tighter of the Frame Rate setting and the Reflex cap
	 * (reflexUseFPSLimit). Zero when uncapped. */
	[[nodiscard]] double GetTargetFrameRate() const;
	/** @brief The Frame Rate setting's cap alone, or the refresh rate under vertical sync. Zero when uncapped. */
	[[nodiscard]] double GetFrameRateSettingLimit() const;
	/** @brief Returns the rendered-frame cap after accounting for fixed frame generation. */
	[[nodiscard]] double GetRenderedFrameRateLimit() const;
	/** @brief Returns the fixed DLSS-G multiplier clamped to the reported hardware limit. */
	[[nodiscard]] uint32_t GetFixedDLSSGMultiplier() const;
	HRESULT PresentWithFrameGeneration(IDXGISwapChain* a_swapChain, UINT a_syncInterval, UINT a_flags,
		const std::function<HRESULT(IDXGISwapChain*, UINT, UINT)>& a_present);

	float projectionPosScaleX = 0.0f;
	float projectionPosScaleY = 0.0f;


	void PostDisplay();
	void PerformUpscaling();
	void UpscaleDepth();
	/** @brief The frame's jitter in UV of its render-size textures, as the depth upscale takes it off. Zero when the frame is not
	 * upscaled. Render thread. */
	[[nodiscard]] float2 RenderJitterUv() const;
	/** @brief The depth upscale's constants for this frame: the jitter, and the wide kernel's choice with its hysteresis. */

	static double GetRefreshRate(HWND a_window);

	/**
	 * @brief Runs a_effects, the world's end-of-frame effects, with the upscaler before them and the scene's copies after.
	 * CS's own post chain calls it. Render thread.
	 */
	static void AroundEndOfFrame(const std::function<void()>& a_effects);

private:
	static constexpr size_t kUpscaleMethodCount = static_cast<size_t>(UpscaleMethod::kXeSS) + 1;


	void BeginRenderFrame();
	/** @brief Render thread, at the frame's start: applies a test run's pending upscale method and frame generation switches. */
	void ApplyTestRequests();
	/** @brief Render thread, in test runs: counts frames and logs the per-second [FGTEST] line and its stall lines. */
	void LogFrameGenTestStats();
	ID3D11Resource* CaptureHudlessColor();
	/** @brief The texture the upscaler's evaluate writes: the display colour. Null when there is none. */
	ID3D11Texture2D* UpscaledResource() const;
	/** @brief Frame generation's hudless colour for the adopted revision. Null while that revision has none. */
	ID3D11Texture2D* HudlessResource() const;
	bool CopyHudlessColor(ID3D11ShaderResourceView* a_source);
	void PrepareFrameGeneration(ID3D11Resource* a_hudlessColor);

	struct Main_UpdateJitter
	{
		static void thunk(RE::BSGraphics::State* a_state);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;
		static bool Register();
	};
};
