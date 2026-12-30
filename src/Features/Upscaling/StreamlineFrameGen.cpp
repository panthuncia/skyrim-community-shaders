// Frame generation (DLSS-G and FSR-FG): the plugins' load changes, their options and state, and each frame's inputs.

#include "StreamlineInternal.h"

#include "../../Globals.h"
#include "../../RenderGraph/Fatal.h"
#include "../../RenderGraph/Native/Native.h"
#include "../../State.h"
#include "UpscalingPasses.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <span>
#include <utility>

using namespace StreamlineDetail;

namespace StreamlineDetail
{
	bool cs_FindDLSSGFunctions()
	{
		const bool options = cs_FindFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", g_sl.slDLSSGSetOptions);
		return cs_FindFunction(sl::kFeatureDLSS_G, "slDLSSGGetState", g_sl.slDLSSGGetState) && options;
	}

	bool cs_FindFSRFrameGenFunctions()
	{
		const bool options = cs_FindFunction(sl::kFeatureFSR_G, "slFSRFrameGenerationSetOptions", g_sl.slFSRFrameGenerationSetOptions);
		const bool state = cs_FindFunction(sl::kFeatureFSR_G, "slFSRGetFrameGenState", g_sl.slFSRGetFrameGenState);
		return cs_FindFunction(sl::kFeatureFSR_G, "slFSRFrameGenerationCompleteSwapchainTeardown", g_sl.slFSRFrameGenerationCompleteSwapchainTeardown) && options && state;
	}
}

namespace
{
	bool ReconcileFgFeatureLoad(sl::Feature a_feature, std::atomic<bool>& a_desired, std::atomic<bool>& a_current, bool a_mayLoad)
	{
		const bool want = a_desired.load(std::memory_order_acquire);
		if (want == a_current.load(std::memory_order_acquire))
			return true;
		// The next swap chain is not made for this feature. The request that wants it loads it.
		if (want && !a_mayLoad)
			return true;
		if (!g_sl.slSetFeatureLoaded || g_sl.slSetFeatureLoaded(a_feature, want) != sl::Result::eOk)
			return false;
		a_current.store(want, std::memory_order_release);
		if (a_feature == sl::kFeatureFSR_G && !want)
			g_fsrfgOwnsPresent.store(false, std::memory_order_release);
		// Nothing calls these while they are loaded: the surface is not ready and the mode is off.
		if (want && a_feature == sl::kFeatureFSR_G)
			(void)cs_FindFSRFrameGenFunctions();
		// DLSS-G's options and state calls are made unchecked from here on.
		if (want && a_feature == sl::kFeatureDLSS_G)
			return cs_FindDLSSGFunctions();
		return true;
	}
}

void Streamline::CaptureDLSSGPresentState()
{
	if (!initialized || !featureDLSSG ||
		!g_dlssgCurrentlyLoaded.load(std::memory_order_acquire) || !g_sl.DlssgOn())
		return;
	sl::DLSSGState state{};
	if (g_sl.slDLSSGGetState(g_sl.viewport, state, nullptr) == sl::Result::eOk) {
		// A DLSS-G that does not generate is silent otherwise, and simply halves the frame rate.
		static uint32_t s_dlssgLastPresented = UINT32_MAX;
		if (const uint32_t prev = std::exchange(s_dlssgLastPresented, state.numFramesActuallyPresented);
			prev != state.numFramesActuallyPresented && prev != UINT32_MAX && state.numFramesActuallyPresented < 2u)
			logger::warn("[Streamline] DLSS-G stopped generating: presenting {} (was {})",
				state.numFramesActuallyPresented, prev);
		g_sl.dlssgVsyncSupported.store(state.bIsVsyncSupportAvailable == sl::Boolean::eTrue,
			std::memory_order_release);
		static uint32_t s_lastStatus = UINT32_MAX;
		const uint32_t status = static_cast<uint32_t>(state.status);
		if (std::exchange(s_lastStatus, status) != status) {
			if (status == 0u) {
				logger::info("[Streamline] DLSS-G status OK (presenting {} frames, max {})",
					state.numFramesActuallyPresented, state.numFramesToGenerateMax);
			} else {
				logger::warn("[Streamline] DLSS-G NOT generating - status 0x{:X}{}{}{}{}{} (presenting {})",
					status,
					(status & 0x1) ? " resolutionTooLow" : "",
					(status & 0x2) ? " reflexNotDetectedAtRuntime" : "",
					(status & 0x4) ? " hdrFormatNotSupported" : "",
					(status & 0x8) ? " commonConstantsInvalid" : "",
					(status & 0x10) ? " getCurrentBackBufferIndexNotCalled" : "",
					state.numFramesActuallyPresented);
			}
		}
		g_sl.frameGenerationMultiplier.store(
			std::max(state.numFramesActuallyPresented, 1u), std::memory_order_release);
		g_sl.dlssgCloneTagsPrimed.store(true, std::memory_order_release);
	}
}

/**
 * @brief FSR-FG's inputs as the UI stage's pass, after the hudless copy (UpscalingPasses::QueueFrameGenInputs): the frame's constants
 * now, then the tags and the prepare on the pass's own command list when it records. The recording captures by value, so a replayed one
 * records the same prepare again.
 */
static sl::Result cs_RecordFrameGenInputs(const Streamline::Sizes& a_sizes)
{
	sl::FrameToken* token = RenderFrameToken();
	if (!token) {
		Streamline::NoteFrameGenSkip("Streamline gave no frame token");
		return sl::Result::eOk;
	}
	// One prepare a frame.
	static uint32_t s_queuedFrame = UINT32_MAX;
	const uint32_t frame = g_sl.renderFrameId.load(std::memory_order_acquire);
	if (s_queuedFrame == frame) {
		Streamline::NoteFrameGenSkip("the render frame's id was already prepared");
		return sl::Result::eOk;
	}
	// Frame generation's own viewport, apart from the upscalers' tags and constants.
	const sl::ViewportHandle viewport{ 1 };
	sl::Constants consts;
	if (!cs_BuildConstants(consts, globals::state->ShouldResetHistory())) {
		Streamline::NoteFrameGenSkip("the camera constants are not finite");
		return sl::Result::eOk;
	}
	if (const sl::Result constantsRes = g_sl.slSetConstants(consts, *token, viewport); constantsRes != sl::Result::eOk) {
		logger::error("[Streamline] slSetConstants failed for viewport 1 (result {})", static_cast<int>(constantsRes));
		return constantsRes;
	}

	auto record = [=](void* a_list, std::span<const RenderGraph::Engine::Native::ExternalImageInfo> a_infos) {
		// Lifecycles that make no copy: the prepare reads the depth and the motion vectors in this list, and the hudless stays as it
		// is until the present. Streamline's copies for eOnlyValidNow are never moved out of UNDEFINED on Vulkan.
		static constexpr std::array<ImageTag, 3> kTags{ {
			{ sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate },
			{ sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate },
			{ sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, true },
		} };
		const ImageTags tags(a_infos, kTags, a_sizes);
		if (const sl::Result tagRes = tags.Set(*token, viewport, a_list); tagRes != sl::Result::eOk) {
			logger::error("[Streamline] slSetTagForFrame failed for FSR-FG's inputs (result {})", static_cast<int>(tagRes));
			return false;
		}
		const sl::BaseStructure* inputs[] = { &viewport };
		const sl::Result evalRes = g_sl.slEvaluateFeature(sl::kFeatureFSR_G, *token, inputs, static_cast<uint32_t>(std::size(inputs)), static_cast<sl::CommandBuffer*>(a_list));
		if (evalRes != sl::Result::eOk && evalRes != sl::Result::eWarnOutOfVRAM) {
			logger::error("[Streamline] slEvaluateFeature failed for FSR-FG's inputs (result {})", static_cast<int>(evalRes));
			return false;
		}
		return true;
	};
	if (!UpscalingPasses::Get().QueueFrameGenInputs("Streamline FSR-FG inputs", std::move(record))) {
		Streamline::NoteFrameGenSkip("the UI stage's schedule holds no inputs pass for this frame's textures yet");
		return sl::Result::eOk;
	}
	static std::once_flag logged;
	std::call_once(logged, [] { logger::info("[Streamline] FSR-FG's inputs are the UI stage's pass"); });
	g_sl.fsrfgPreparedThisFrame.store(true, std::memory_order_release);
	s_queuedFrame = frame;
	return sl::Result::eOk;
}

/**
 * @brief DLSS-G reads the options' viewport, where the upscalers set the frame's constants. Without an upscaler this sets them,
 * once a frame. False when the frame has none.
 */
static bool cs_EnsureDLSSGConstants()
{
	sl::FrameToken* token = RenderFrameToken();
	if (!token)
		return false;
	const uint32_t frame = g_sl.renderFrameId.load(std::memory_order_acquire);
	if (g_viewport0ConstantsFrame.load(std::memory_order_acquire) == frame)
		return true;
	sl::Constants consts;
	if (!cs_BuildConstants(consts, globals::state->ShouldResetHistory()))
		return false;
	if (const sl::Result constantsRes = g_sl.slSetConstants(consts, *token, g_sl.viewport); constantsRes != sl::Result::eOk) {
		logger::error("[Streamline] slSetConstants failed for DLSS-G's viewport (result {})", static_cast<int>(constantsRes));
		return false;
	}
	g_viewport0ConstantsFrame.store(frame, std::memory_order_release);
	return true;
}

/**
 * @brief DLSS-G's tags as the UI stage's pass, after the hudless copy (UpscalingPasses::QueueFrameGenInputs): the depth, motion
 * vector and hudless tags on the pass's command list. Each is tagged valid only now, so Streamline copies it in the state the
 * pass declares, and DLSS-G reads the copies at the present. False when the frame's pass is not queued.
 */
static bool cs_RecordDLSSGInputs()
{
	sl::FrameToken* token = RenderFrameToken();
	if (!token)
		return false;
	static uint32_t s_queuedFrame = UINT32_MAX;
	const uint32_t frame = g_sl.renderFrameId.load(std::memory_order_acquire);
	if (s_queuedFrame == frame)
		return true;
	const sl::ViewportHandle viewport = g_sl.viewport;

	auto record = [=, sizes = Streamline::Sizes::Current()](void* a_list, std::span<const RenderGraph::Engine::Native::ExternalImageInfo> a_infos) {
		static constexpr std::array<ImageTag, 3> kTags{ {
			{ sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow },
			{ sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow },
			{ sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eOnlyValidNow, true },
		} };
		const ImageTags tags(a_infos, kTags, sizes);
		if (const sl::Result tagRes = tags.Set(*token, viewport, a_list); tagRes != sl::Result::eOk) {
			logger::error("[Streamline] slSetTagForFrame failed for DLSS-G's inputs (result {})", static_cast<int>(tagRes));
			return false;
		}
		return true;
	};
	if (!UpscalingPasses::Get().QueueFrameGenInputs("Streamline DLSS-G inputs", std::move(record)))
		return false;
	static std::once_flag logged;
	std::call_once(logged, [] { logger::info("[Streamline] DLSS-G's inputs are the UI stage's pass"); });
	s_queuedFrame = frame;
	return true;
}

void Streamline::EvaluateFSRFrameGen(bool a_hudless)
{
	// The interpolation itself runs at the present.
	if (!initialized || !featureFSRFG)
		return;
	if (!a_hudless) {
		NoteFrameGenSkip("no hudless colour");
		return;
	}

	const auto sizes = Sizes::Current();
	const sl::Result res = cs_RecordFrameGenInputs(sizes);
	static sl::Result s_loggedRes = sl::Result::eErrorNotInitialized;
	if (std::exchange(s_loggedRes, res) != res)
		logger::info("[Streamline] FSR FG-prepare (UI stage pass) result={} render={}x{}", static_cast<int>(res), sizes.renderWidth, sizes.renderHeight);
}

bool Streamline::EnsureFSRFGPresentState()
{
	// Says when a frame prepared no inputs. A present that finds nothing prepared passes the frame through.
	if (!initialized || !featureFSRFG ||
		!g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire))
		return false;

	const bool prepared = g_sl.fsrfgPreparedThisFrame.load(std::memory_order_acquire);
	static bool s_lastPrepared = true;
	if (std::exchange(s_lastPrepared, prepared) != prepared) {
		if (prepared)
			logger::info("[Streamline] FSR-FG interpolation inputs restored");
		else
			logger::warn("[Streamline] FSR-FG has no interpolation inputs - presenting without interpolation: {}", g_sl.fsrfgSkipReason.load(std::memory_order_acquire));
	}
	return prepared;
}

bool Streamline::SetDLSSGMode(DLSSGMode a_mode)
{
	// The options entry point must not be called while DLSS-G is runtime-unloaded.
	if (!initialized || !featureDLSSG || !g_dlssgCurrentlyLoaded.load(std::memory_order_acquire))
		return false;

	// Clamp the requested multiplier to the reported hardware limit.
	const uint32_t maxFrames = g_sl.dlssgMaxFramesToGenerate.load(std::memory_order_acquire);
	a_mode.numFrames = std::clamp(a_mode.numFrames, 1u, maxFrames > 0u ? maxFrames : UINT32_MAX);

	// Reissue options each frame; cached values only suppress duplicate logging.
	const bool changed = g_sl.dlssgMode != a_mode;

	sl::DLSSGOptions options{};
	options.mode = !a_mode.on      ? sl::DLSSGMode::eOff :
	               a_mode.dynamic  ? sl::DLSSGMode::eDynamic :
	               a_mode.autoMode ? sl::DLSSGMode::eAuto :
	                                 sl::DLSSGMode::eOn;
	options.numFramesToGenerate = a_mode.numFrames;
	if (a_mode.dynamic)
		options.dynamicTargetFrameRate = a_mode.dynamicTargetFps;
	// Retain resources across temporary loading-screen and menu disables.
	options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
	options.mvecDepthWidth = a_mode.sizes.renderWidth;
	options.mvecDepthHeight = a_mode.sizes.renderHeight;
	options.colorWidth = a_mode.sizes.displayWidth;
	options.colorHeight = a_mode.sizes.displayHeight;
	// Streamline copies the inputs into resources of its own before present.
	//
	// eBlockNoClientQueues would avoid the copy, but then the client must wait on DLSSGState::inputsProcessingCompletionFence before it
	// changes a tagged input, which CS does not. It would gain nothing: sl.dlss_g's pacing to the display refresh sets the rendered
	// rate, not the blocked client queue.
	options.queueParallelismMode = sl::DLSSGQueueParallelismMode::eBlockPresentingClientQueue;
	const sl::Result res = g_sl.slDLSSGSetOptions(g_sl.viewport, options);
	if (res != sl::Result::eOk) {
		if (changed)
			logger::warn("[Streamline] slDLSSGSetOptions failed (result {})", static_cast<int>(res));
		return false;
	}
	if (!a_mode.on || !g_sl.DlssgOn())
		g_sl.dlssgCloneTagsPrimed.store(false, std::memory_order_release);
	g_sl.dlssgMode = a_mode;
	if (changed)
		logger::info("[Streamline] DLSS-G mode={} ({}) numFrames={} targetFps={} (max {}) render={}x{} display={}x{}", a_mode.on,
			!a_mode.on ? "off" : a_mode.dynamic ? "dynamic" :
							 a_mode.autoMode    ? "auto" :
												  "on",
			a_mode.numFrames, a_mode.dynamicTargetFps, maxFrames,
			a_mode.sizes.renderWidth, a_mode.sizes.renderHeight, a_mode.sizes.displayWidth, a_mode.sizes.displayHeight);
	return true;
}

namespace
{
	/**
	 * @brief How far before the middle of two rendered frames FFX shows the generated one: average interval / 2 - variance * varianceFactor
	 * - safetyMarginMs. Its swap chain blocks the next frame until then, so while that wait sets the frame rate, each frame can be at most
	 * twice this distance shorter than the average of the last ten.
	 */
	struct FSRPacing
	{
		float safetyMarginMs;
		float varianceFactor;
	};

	// While a limit holds the rate, the generated frame belongs in the middle: any offset drifts against the display's refresh and drops a
	// frame when it reaches one.
	constexpr FSRPacing kPacingAtLimit{ 0.01f, 0.0f };
	// Otherwise a slow stretch (a load, a heavy view, the game out of focus) would hold the frame rate down for minutes with a margin that
	// small. This is AMD's tuning set A (ffx_api_types.h), which gets back to full speed within a second or two.
	constexpr FSRPacing kPacingFree{ 0.75f, 0.1f };

	std::atomic<bool> g_fsrColorHDR{ false };
	std::atomic<bool> g_fsrPacedAtLimit{ false };

	sl::Result ApplyFSROptions(bool a_enable, bool a_hdr, const FSRPacing& a_pacing)
	{
		sl::FSRFrameGenOptions options{};
		options.enabled = a_enable ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		options.colorBuffersHDR = a_hdr ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		options.pacingSafetyMarginMs = a_pacing.safetyMarginMs;
		options.pacingVarianceFactor = a_pacing.varianceFactor;
		// CS replaces the swap chain itself (NativePresenter).
		options.hostRecreatesSwapchain = sl::Boolean::eTrue;
		return g_sl.slFSRFrameGenerationSetOptions(g_sl.viewport, options);
	}
}

void Streamline::UpdateFSRFrameGenPacing(bool a_limiterHoldsRate)
{
	if (a_limiterHoldsRate == g_fsrPacedAtLimit.load(std::memory_order_relaxed) || !g_fsrfgOwnsPresent.load(std::memory_order_acquire) ||
		!g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire))
		return;
	if (ApplyFSROptions(true, g_fsrColorHDR.load(std::memory_order_acquire), a_limiterHoldsRate ? kPacingAtLimit : kPacingFree) == sl::Result::eOk)
		g_fsrPacedAtLimit.store(a_limiterHoldsRate, std::memory_order_relaxed);
}

bool Streamline::SetFSRFrameGen(bool a_enable, bool a_hdr)
{
	// The caller retries until the runtime-loaded plugin accepts the option.
	if (!initialized || !featureFSRFG || !g_sl.slFSRFrameGenerationSetOptions || !g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire))
		return false;

	const sl::Result res = ApplyFSROptions(a_enable, a_hdr, g_fsrPacedAtLimit.load(std::memory_order_relaxed) ? kPacingAtLimit : kPacingFree);
	if (res != sl::Result::eOk) {
		logger::error("[Streamline] slFSRFrameGenerationSetOptions failed (result {})", static_cast<int>(res));
		return false;
	}
	g_fsrColorHDR.store(a_hdr, std::memory_order_release);
	g_fsrfgOwnsPresent.store(a_enable, std::memory_order_release);
	if (!a_enable)
		g_sl.frameGenerationMultiplier.store(1, std::memory_order_release);
	logger::info("[Streamline] FSR frame generation {} (colorBuffersHDR={})",
		a_enable ? "enabled" : "disabled", a_hdr);
	return true;
}

void Streamline::CaptureFSRFrameGenState()
{
	if (!initialized || !featureFSRFG || !g_sl.slFSRGetFrameGenState)
		return;
	sl::FSRFrameGenState state{};
	const sl::Result res = g_sl.slFSRGetFrameGenState(g_sl.viewport, state);
	if (res == sl::Result::eOk) {
		g_sl.frameGenerationMultiplier.store(
			std::max(state.numFramesActuallyPresented, 1u), std::memory_order_release);
		g_sl.fsrTotalPresentedFrames.store(state.totalPresentedFrames, std::memory_order_release);
		// CS records each frame's prepare and its present on the submission thread, in order. A present that found a
		// frame prepared for another one means that order broke.
		if (state.foreignPreparedFrames != 0)
			RenderGraph::Fatal("frame generation", fmt::format("FSR-FG presented {} frame(s) with another frame's prepared inputs; the native submission order broke",
													   state.foreignPreparedFrames));
		static uint32_t s_fsrLastPresented = UINT32_MAX;
		if (const uint32_t prev = std::exchange(s_fsrLastPresented, state.numFramesActuallyPresented); prev != state.numFramesActuallyPresented) {
			if (prev != UINT32_MAX && state.numFramesActuallyPresented < 2u)
				logger::warn("[Streamline] FSR-FG stopped generating: presenting {} (was {}), total presented {}",
					state.numFramesActuallyPresented, prev, state.totalPresentedFrames);
			else
				logger::info("[Streamline] FSR-FG presenting {} frame(s) (was {}), total presented {}",
					state.numFramesActuallyPresented, prev, state.totalPresentedFrames);
		}
	} else {
		static sl::Result s_lastFsrStateRes = sl::Result::eOk;
		if (std::exchange(s_lastFsrStateRes, res) != res)
			logger::warn("[Streamline] slFSRGetFrameGenState failed (result {}) - Post-FG FPS falls back to an estimate",
				static_cast<int>(res));
	}
}

uint64_t Streamline::GetTotalPresentedFrames() const
{
	return g_sl.fsrTotalPresentedFrames.load(std::memory_order_acquire);
}

void Streamline::QueryDLSSGCapabilities()
{
	// Streamline requires this state query on the present thread.
	if (!initialized || !featureDLSSG ||
		!g_dlssgCurrentlyLoaded.load(std::memory_order_acquire))
		return;
	if (g_sl.dlssgMaxFramesToGenerate.load(std::memory_order_acquire) != 0u)
		return;
	sl::DLSSGState state{};
	if (g_sl.slDLSSGGetState(g_sl.viewport, state, nullptr) == sl::Result::eOk && state.numFramesToGenerateMax > 0u) {
		g_sl.dlssgMaxFramesToGenerate.store(state.numFramesToGenerateMax, std::memory_order_release);
		g_sl.dlssgDynamicSupported.store(state.bIsDynamicMFGSupported == sl::Boolean::eTrue, std::memory_order_release);
		logger::info("[Streamline] DLSS-G numFramesToGenerateMax = {} (max {}x multiplier), DynamicMFG supported = {}",
			state.numFramesToGenerateMax, state.numFramesToGenerateMax + 1u, state.bIsDynamicMFGSupported == sl::Boolean::eTrue);
	}
}

uint32_t Streamline::GetDLSSGMaxFramesToGenerate() const
{
	return g_sl.dlssgMaxFramesToGenerate.load(std::memory_order_acquire);
}

uint32_t Streamline::GetFrameGenerationMultiplier() const
{
	return g_sl.frameGenerationMultiplier.load(std::memory_order_acquire);
}

bool Streamline::IsDLSSGVsyncSupported() const
{
	return g_sl.dlssgVsyncSupported.load(std::memory_order_acquire);
}

bool Streamline::IsDLSSGDynamicSupported() const
{
	return g_sl.dlssgDynamicSupported.load(std::memory_order_acquire);
}

// Logs why DLSS-G is on the passthrough path, when the reason changes.
static void cs_NoteDlssgTagSkip(const char* a_reason)
{
	static const char* s_last = nullptr;
	const char* const prev = std::exchange(s_last, a_reason);
	if (prev == a_reason)
		return;
	if (a_reason)
		logger::warn("[Streamline] DLSS-G tagging real inputs SKIPPED ({}) - passthrough present, no frames generated", a_reason);
	else
		logger::info("[Streamline] DLSS-G tagging real inputs again");
}

void Streamline::TagDLSSGResources(bool a_hudless)
{
	// DLSS-G interpolates from these tags at present, through Streamline's present hook. The UI stage's pass records them after the
	// hudless copy, inside the stage's epoch.
	if (!initialized || !featureDLSSG) {
		cs_NoteDlssgTagSkip("DLSS-G unavailable");
		return;
	}

	// Every gameplay frame has its constants, tagged or not.
	const bool constants = cs_EnsureDLSSGConstants();
	const char* const skipped = [&]() -> const char* {
		if (!a_hudless)
			return "the graph holds no hudless colour";
		if (!g_sl.dlssgCloneTagsPrimed.load(std::memory_order_acquire))
			return "clone tags not primed yet";
		if (!constants)
			return "the frame has no constants";
		return cs_RecordDLSSGInputs() ? nullptr : "the inputs pass is not scheduled yet";
	}();
	cs_NoteDlssgTagSkip(skipped);
	if (skipped)
		ClearDLSSGTags();
	else
		g_sl.dlssgTaggedThisFrame = true;
}

void Streamline::ClearDLSSGTags()
{
	if (!initialized || !featureDLSSG)
		return;

	sl::FrameToken* token = RenderFrameToken();
	if (!token)
		return;

	// Null tags force passthrough when interpolation inputs are unavailable.
	sl::ResourceTag tags[] = {
		sl::ResourceTag{ nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, nullptr },
		sl::ResourceTag{ nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, nullptr },
		sl::ResourceTag{ nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eOnlyValidNow, nullptr },
	};
	// Null tags copy nothing, so they need no command list. The inputs pass did not run for this frame.
	if (const sl::Result tagResult = g_sl.slSetTagForFrame(*token, g_sl.viewport, tags, static_cast<uint32_t>(std::size(tags)), nullptr); tagResult == sl::Result::eOk)
		g_sl.dlssgTaggedThisFrame = true;
	else
		logger::error("[Streamline] DLSS-G passthrough tags failed (result {})", static_cast<int>(tagResult));
}

bool Streamline::EnsureDLSSGPresentTag()
{
	// Supply passthrough tags when the render pass did not provide interpolation inputs.
	if (!initialized || !featureDLSSG ||
		!g_dlssgCurrentlyLoaded.load(std::memory_order_acquire))
		return false;
	// Also logs where TagDLSSGResources was never called (paused, a menu is open, or the presenter was not ready).
	const bool hadRealTags = g_sl.dlssgTaggedThisFrame;
	if (!hadRealTags)
		ClearDLSSGTags();
	static bool s_lastHadRealTags = true;
	if (std::exchange(s_lastHadRealTags, hadRealTags) != hadRealTags) {
		if (hadRealTags)
			logger::info("[Streamline] DLSS-G interpolation inputs restored");
		else
			logger::warn("[Streamline] DLSS-G falling back to passthrough tags - render pass submitted no interpolation inputs this frame");
	}
	return hadRealTags;
}

bool Streamline::CompleteSwapchainTeardown(FrameGen::Method a_madeFor)
{
	// The render thread turned DLSS-G's mode off before it asked for this change (TurnDLSSGOffBeforeSwapchainChange), and its mode
	// fields are not touched here.
	g_sl.dlssgCloneTagsPrimed.store(false, std::memory_order_release);

	if (g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire)) {
		const bool releaseFeatureContext = !g_fsrfgDesiredLoaded.load(std::memory_order_acquire);
		if (!g_sl.slFSRFrameGenerationCompleteSwapchainTeardown)
			g_fsrfgCurrentlyLoaded.store(false, std::memory_order_release);
		else if (!g_sl.slFSRFrameGenerationCompleteSwapchainTeardown(releaseFeatureContext))
			return false;
	}

	const bool dlssgReconciled = ReconcileFgFeatureLoad(
		sl::kFeatureDLSS_G, g_dlssgDesiredLoaded, g_dlssgCurrentlyLoaded, a_madeFor == FrameGen::Method::kDLSSG);
	const bool fsrfgReconciled = ReconcileFgFeatureLoad(
		sl::kFeatureFSR_G, g_fsrfgDesiredLoaded, g_fsrfgCurrentlyLoaded, a_madeFor == FrameGen::Method::kFSR);
	return dlssgReconciled && fsrfgReconciled;
}

void Streamline::TurnDLSSGOffBeforeSwapchainChange()
{
	if (!initialized || !featureDLSSG || !g_dlssgCurrentlyLoaded.load(std::memory_order_acquire) || !g_sl.DlssgOn())
		return;
	// Streamline asks for the mode off before any swap chain change. The presents already queued take it, then the change runs.
	if (!SetDLSSGMode({ .sizes = g_sl.dlssgMode->sizes }))
		RenderGraph::Fatal("frame generation", "DLSS-G refused its mode off before a swap chain change");
	logger::info("[Streamline] DLSS-G mode off before a swap chain change");
}

void Streamline::SetDLSSGDesiredLoaded(bool a_loaded)
{
	g_dlssgDesiredLoaded.store(a_loaded, std::memory_order_release);
}

bool Streamline::IsDLSSGLoaded() const
{
	return g_dlssgCurrentlyLoaded.load(std::memory_order_acquire);
}

bool Streamline::IsDLSSGLoadSettled() const
{
	return g_dlssgDesiredLoaded.load(std::memory_order_acquire) ==
	       g_dlssgCurrentlyLoaded.load(std::memory_order_acquire);
}

void Streamline::SetFSRFGDesiredLoaded(bool a_loaded)
{
	g_fsrfgDesiredLoaded.store(a_loaded, std::memory_order_release);
}

bool Streamline::IsFSRFGLoaded() const
{
	return g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire);
}

bool Streamline::IsFSRFGLoadSettled() const
{
	return g_fsrfgDesiredLoaded.load(std::memory_order_acquire) ==
	       g_fsrfgCurrentlyLoaded.load(std::memory_order_acquire);
}

bool Streamline::IsFSRFGPresentOwner() const
{
	return g_fsrfgOwnsPresent.load(std::memory_order_acquire);
}
