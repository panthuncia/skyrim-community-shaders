#pragma once

#include "Features/Upscaling/PresentationConfig.h"
#include "Features/Upscaling/UpscalerMemory.h"

#include <cstdint>
#include <d3d11.h>
#include <optional>
#include <string>
#include <vector>

// Streamline and community upscalers. On the native
// device (Vulkan or D3D12), which BasicRHI creates through Streamline's manual hooking (DeviceCreateInfo::streamlineHost), with the
// evaluate as a pass of the post stage (Upscaling's evaluate pass, UpscalingPasses::QueueEvaluate).

class Streamline
{
public:
	static Streamline* GetSingleton();

	/**
	 * @brief Before the native device exists: loads the interposer and initializes Streamline for the native backend
	 * (manual hooking). a_adapterLuid names the adapter the device is made on: DLSS-G loads only when that adapter has the
	 * optical flow hardware, and nothing of NVIDIA's loads when it is another vendor's. False, logged, when Streamline cannot run; the device is then made without it.
	 */
	bool InitializeForNative(uint64_t a_adapterLuid);

	/**
	 * @brief After the device and before the first swap chain: unloads DLSS-G, which would otherwise attach to a swap
	 * chain made without a presentation layer. The frame generation controller loads it again through a presentation replacement.
	 */
	void UnloadDLSSGBeforeFirstSwapchain();

	/** @brief The interposer CS loaded (an HMODULE), after InitializeForNative. Null before or without it. */
	[[nodiscard]] void* InterposerModule() const;
	/** @brief The sl::Feature values slInit loaded. */
	[[nodiscard]] const std::vector<uint32_t>& LoadedFeatures() const { return loadedFeatures; }
	/** @brief The plugins' directory (sl.common.dll's), after InitializeForNative. */
	[[nodiscard]] const std::wstring& PluginDirectory() const { return pluginDirectory; }

	/**
	 * @brief Once the native device exists: resolves feature support on its adapter (a_vkPhysicalDevice on Vulkan, with
	 * its VkInstance and vkGetInstanceProcAddr, else the adapter a_luid names).
	 */
	void SetNativeDevice(void* a_vkInstance, void* a_vkGetInstanceProcAddr, void* a_vkPhysicalDevice, uint64_t a_luid);

	/** @brief Returns whether feature support is final for this session. */
	[[nodiscard]] bool IsFeatureSupportResolved() const { return deviceSet || unavailable; }

	/** @brief Disables interposition when no Streamline feature is configured. */
	void MarkUnavailable() { unavailable = true; }
	[[nodiscard]] bool IsUnavailable() const { return unavailable; }
	/** @brief Whether the game runs on a GPU known not to be NVIDIA's, where DLSS, DLSS-G and Reflex are never asked for. */
	[[nodiscard]] bool IsOtherVendorGPU() const { return gpuVendor != 0 && gpuVendor != kVendorNvidia; }
	/** @brief The name of the GPU the game runs on, after InitializeForNative. Empty when it could not be read. */
	[[nodiscard]] const std::string& GpuName() const { return gpuName; }
	[[nodiscard]] bool IsDLSSSupported() const { return featureDLSS; }
	[[nodiscard]] bool IsReflexSupported() const { return featureReflex; }
	[[nodiscard]] bool IsDLSSGSupported() const { return featureDLSSG; }
	[[nodiscard]] bool IsXeSSSupported() const { return featureXeSS; }
	/** @brief True when XeSS would use its XMX path (Intel Arc) rather than the softer DP4a fallback. */
	[[nodiscard]] bool IsXeSSHardwareAccelerated() const { return featureXeSS && isIntelGPU; }
	[[nodiscard]] bool IsFSRSupported() const { return featureFSR; }
	[[nodiscard]] bool IsFSRFGSupported() const { return featureFSRFG; }
	/** @brief Whether FSR frame generation was left out because the graphics driver offers too few graphics queues for it. */
	[[nodiscard]] bool FSRFGLacksQueues() const { return fsrfgLacksQueues; }

	/** @brief Outcome of one regular upscaler evaluation. */
	enum class EvaluationResult : uint8_t
	{
		kReady,
		kSkipped,
		kFailed,
	};

	/** @brief a_preset is Upscaling::Settings::presetDLSS. */
	[[nodiscard]] EvaluationResult EvaluateDLSS(uint32_t a_renderWidth, uint32_t a_renderHeight,
		uint32_t a_outputWidth, uint32_t a_outputHeight,
		uint32_t a_qualityMode, uint32_t a_preset,
		float a_jitterX, float a_jitterY);

	[[nodiscard]] EvaluationResult EvaluateXeSS(uint32_t a_renderWidth, uint32_t a_renderHeight,
		uint32_t a_outputWidth, uint32_t a_outputHeight,
		uint32_t a_qualityMode,
		float a_jitterX, float a_jitterY);

	[[nodiscard]] EvaluationResult EvaluateFSR(uint32_t a_renderWidth, uint32_t a_renderHeight,
		uint32_t a_outputWidth, uint32_t a_outputHeight,
		uint32_t a_qualityMode, float a_sharpness,
		float a_jitterX, float a_jitterY);

	/** @brief Render thread. The frame drew the world without its upscaler, so the next evaluate starts the upscaler's history again. */
	static void NoteWorldWithoutUpscaler();

	/**
	 * @brief Render thread, each world render. Frees the memory of the upscalers other than a_running, the adopted revision's, once the GPU has
	 * finished their last evaluate. The free runs on the submission thread. Frame generation keeps its own.
	 */
	static void FreeUnusedUpscalers(std::optional<UpscalerMemory::Kind> a_running);

	/** @brief Prepares FSR frame generation independently of the active upscaler. a_hudless: the frame's hudless colour was copied. */
	[[nodiscard]] bool EvaluateFSRFrameGen(bool a_hudless,
		uint32_t a_renderWidth, uint32_t a_renderHeight,
		uint32_t a_outputWidth, uint32_t a_outputHeight,
		float a_jitterX, float a_jitterY);

	[[nodiscard]] bool SetFSRFrameGen(bool a_enable, bool a_hdr,
		bool a_debugView = false, bool a_debugTearLines = false, bool a_debugPacingLines = false,
		bool a_onlyPresentGenerated = false);

	void CaptureFSRFrameGenState();

	/** @brief Updates Reflex and its optional frame-limit interval in microseconds. a_useMarkers: it paces from the PCL markers. */
	void UpdateReflex(bool a_enable, bool a_boost, bool a_useMarkers, uint32_t a_frameLimitUs = 0);

	enum class PclMarker : uint32_t
	{
		SimulationStart = 0,
		SimulationEnd = 1,
		RenderSubmitStart = 2,
		RenderSubmitEnd = 3,
		PresentStart = 4,
		PresentEnd = 5,
		TriggerFlash = 7,
	};

	void SetPCLMarker(PclMarker a_marker);
	/** @brief The render frame id the markers use now. Native's present queues it with the present (PresentMarkersOnSubmit). */
	uint32_t MarkerFrameId() const;
	/** @brief a_marker for the render frame a_frameId, from any thread (the submission thread). */
	void SetPCLMarkerForFrame(PclMarker a_marker, uint32_t a_frameId);
	/**
	 * @brief Whether native's submission thread sets PresentStart and PresentEnd around the swap chain's Present, the call that
	 * presents. The render thread only queues that present.
	 */
	static bool PresentMarkersOnSubmit();

	/**
	 * @brief Native's render thread, before a routed render's adoption: Reflex's sleep, which applies the frame limit and low-latency
	 * pacing to renders. The game thread's input poll does not sleep while the render thread runs.
	 */
	void ReflexSleepRender();
	/** @brief Whether ReflexSleepRender sleeps now (Reflex on and pacing renders). Render thread. */
	bool ReflexSleepsRender() const;
	/** @brief Whether native's render thread marks each render frame's simulation for Reflex (ReflexSleepRender). */
	static bool RenderThreadSimulationMarkers();

	/** @brief Updates DLSS-G mode and generated-frame count. */
	bool SetDLSSGMode(bool a_enable, uint32_t a_renderWidth, uint32_t a_renderHeight, uint32_t a_displayWidth, uint32_t a_displayHeight,
		uint32_t a_numFramesToGenerate = 1, bool a_autoMode = false, bool a_dynamic = false,
		float a_dynamicTargetFps = 0.0f);

	/** @brief Establishes the Streamline frame ID at render-frame start. */
	void BeginRenderFrame();

	/** @brief Queries and caches DLSS-G capabilities on the present thread. */
	void QueryDLSSGCapabilities();

	/** @brief Updates DLSS-G state after the real present completes. */
	void CaptureDLSSGPresentState();
	[[nodiscard]] uint32_t GetDLSSGMaxFramesToGenerate() const;

	/** @brief Returns the latest number of frames presented per rendered frame. */
	[[nodiscard]] uint32_t GetFrameGenerationMultiplier() const;
	/** @brief Running total of frames the FSR-FG swapchain has presented; difference for the true rate. */
	[[nodiscard]] uint64_t GetTotalPresentedFrames() const;
	/** @brief True when DLSS-G reports vertical sync is usable while it is generating (SL-VSYNC-011). */
	[[nodiscard]] bool IsDLSSGVsyncSupported() const;
	[[nodiscard]] bool IsDLSSGDynamicSupported() const;

	/** @brief Sets the desired DLSS-G runtime load state. */
	void SetDLSSGDesiredLoaded(bool a_loaded);
	[[nodiscard]] bool IsDLSSGLoaded() const;
	[[nodiscard]] bool IsDLSSGLoadSettled() const;

	/** @brief Sets the desired FSR frame-generation runtime load state. */
	void SetFSRFGDesiredLoaded(bool a_loaded);
	[[nodiscard]] bool IsFSRFGLoaded() const;
	[[nodiscard]] bool IsFSRFGLoadSettled() const;
	[[nodiscard]] bool IsFSRFGPresentOwner() const;

	/**
	 * @brief Tags DLSS-G's inputs for the frame, which the UI stage's inputs pass hands on. a_hudless: the frame's hudless colour was
	 * copied.
	 */
	void TagDLSSGResources(bool a_hudless, uint32_t a_renderWidth, uint32_t a_renderHeight,
		uint32_t a_displayWidth, uint32_t a_displayHeight, float a_jitterX, float a_jitterY);

	void ClearDLSSGTags();
	[[nodiscard]] bool EnsureDLSSGPresentTag();

	/**
	 * @brief Turns DLSS-G's mode off before the swap chain is replaced or resized, as Streamline asks. The controller
	 * turns it on again once the new swap chain is adopted. Render thread.
	 */
	void TurnDLSSGOffBeforeSwapchainChange();
	/** @brief FSR-FG counterpart: passes frames through when the render pass prepared none. */
	bool EnsureFSRFGPresentState();

	/**
	 * @brief Notes why the current render frame prepares no FSR-FG inputs, for the warning when the inputs stop. a_reason must be a
	 * string literal. Render thread.
	 */
	static void NoteFrameGenSkip(const char* a_reason);

	/**
	 * @brief Runs between a swap chain's destruction and the next one's creation: FFX's swap chain teardown and the frame
	 * generation features' load changes, which Streamline allows only while no swap chain exists. A feature loads only for a swap
	 * chain made for its method, a_madeFor.
	 */
	static bool CompleteSwapchainTeardown(FrameGen::Method a_madeFor);

private:
	Streamline() = default;

	bool Initialize();

	bool triedInit = false;
	bool initialized = false;
	std::vector<uint32_t> loadedFeatures;
	std::wstring pluginDirectory;
	bool deviceSet = false;
	// Set when Streamline genuinely cannot be brought up (no plugin dir, missing sl.interposer.dll,
	// unresolvable exports, slInit failure). Never a configuration choice: the interposer is always
	// loaded so every upscaler and frame generation can be switched on in-game without a restart.
	bool unavailable = false;

	bool featureDLSS = false;
	bool featureReflex = false;
	bool featureDLSSG = false;
	bool featureXeSS = false;
	bool featureFSR = false;
	bool featureFSRFG = false;

	// DLSS-G requires VK_NV_optical_flow before Streamline initialization.
	bool dlssgHardware = false;
	bool fsrfgLacksQueues = false;
	// The adapter the device is made on (InitializeForNative), which the DLSS-G hardware probe checks.
	uint64_t nativeAdapterLuid = 0;

	static constexpr uint32_t kVendorNvidia = 0x10DE;
	/** @brief Reads the vendor of nativeAdapterLuid's adapter from DXGI, before slInit: it decides what is loaded. */
	void ReadAdapterVendor();
	uint32_t gpuVendor = 0;  // 0: unknown
	std::string gpuName;
	bool isNvidiaGPU = false;
	bool isIntelGPU = false;
	bool isRTXBelow40Series = false;
};
