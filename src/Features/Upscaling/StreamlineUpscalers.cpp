// The upscalers' evaluates (DLSS, XeSS and FSR): their SDK options, the frame's camera constants, and the evaluate as the post
// stage's pass.

#include "StreamlineInternal.h"

#include "Snapshot/CoreFrame.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "../../Globals.h"
#include "../../RenderGraph/Backend.h"
#include "../../RenderGraph/Frame/HistoryReset.h"
#include "../../RenderGraph/Native/Native.h"
#include "../../RenderGraph/RenderGraphRuntime.h"
#include "../../State.h"
#include "../../Utils/Game.h"
#include "../../Utils/RefusalLog.h"
#include "../Upscaling.h"
#include "UpscalerMemory.h"
#include "UpscalingPasses.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

using namespace StreamlineDetail;

namespace
{
	// The history the upscalers keep between their evaluates. Render thread.
	RenderGraph::Frame::HistoryReset g_upscalerHistory;

	/** @brief Never destroyed: a command list may let go of its evaluate while the process tears down. */
	UpscalerMemory& Memory()
	{
		static auto* memory = new UpscalerMemory;
		return *memory;
	}

	struct SdkUpscaler
	{
		sl::Feature feature;
		const char* name;
	};
	// In UpscalerMemory::Kind's order.
	constexpr std::array<SdkUpscaler, static_cast<std::size_t>(UpscalerMemory::Kind::Count)> kUpscalers{ { { sl::kFeatureDLSS, "DLSS" }, { sl::kFeatureFSR, "FSR" },
		{ sl::kFeatureXeSS, "XeSS" } } };
	static_assert(UpscalerMemory::Kind::DLSS == UpscalerMemory::Kind{ 0 } && UpscalerMemory::Kind::FSR == UpscalerMemory::Kind{ 1 } &&
				  UpscalerMemory::Kind::XeSS == UpscalerMemory::Kind{ 2 });

	const SdkUpscaler& SdkOf(UpscalerMemory::Kind a_kind)
	{
		return kUpscalers[static_cast<std::size_t>(a_kind)];
	}

	/** @brief The SDK's mode for a quality preset. a_modes: native anti-aliasing, then quality to ultra performance. */
	template <class Mode>
	Mode ModeOf(const std::array<Mode, 5>& a_modes, uint32_t a_qualityMode)
	{
		return a_modes[a_qualityMode < a_modes.size() ? a_qualityMode : 1];
	}

	/** @brief What was logged about an upscaler's refused frames. Never destroyed: a late recording may use it while the process ends. */
	Util::RefusalLog& Refusals(UpscalerMemory::Kind a_kind)
	{
		static auto* logs = new std::array<Util::RefusalLog, static_cast<std::size_t>(UpscalerMemory::Kind::Count)>;
		return (*logs)[static_cast<std::size_t>(a_kind)];
	}

	/** @brief One of the frame's calls to an upscaler failed. A driver or a card that cannot run it fails in every frame. */
	void NoteRefused(UpscalerMemory::Kind a_kind, const char* a_call, sl::Result a_result)
	{
		const auto cause = fmt::format("{} failed (result {})", a_call, static_cast<int>(a_result));
		if (Refusals(a_kind).Refused(cause))
			logger::error("[Streamline] {}: {}. Frames have no newly upscaled picture while this lasts (logged once)", SdkOf(a_kind).name, cause);
	}

	/** @brief Frees what an upscaler made for its viewport. Frame generation's plugins have features of their own, which this leaves alone. */
	void FreeUpscaler(UpscalerMemory::Kind a_kind)
	{
		const auto& [feature, name] = SdkOf(a_kind);
		const sl::Result result = g_sl.slFreeResources(feature, g_sl.viewport);
		if (result == sl::Result::eOk)
			logger::info("[Streamline] {} was switched off and the GPU is done with it: its memory is freed", name);
		else if (result == sl::Result::eErrorMissingOrInvalidAPI)
			logger::info("[Streamline] {} was switched off, but its plugin cannot free its memory before the game closes", name);
		else
			logger::warn("[Streamline] {} was switched off, but its memory could not be freed (result {})", name, static_cast<int>(result));
	}
}

static bool cs_AreFinite(const float* a_values, std::size_t a_count)
{
	return std::all_of(a_values, a_values + a_count, [](float a_value) { return std::isfinite(a_value); });
}

static bool cs_IsFiniteMatrix(const Matrix& a_matrix)
{
	return cs_AreFinite(&a_matrix.m[0][0], 16);
}

namespace StreamlineDetail
{
	bool cs_BuildConstants(sl::Constants& a_consts, bool a_reset)
	{
		const auto sizes = Streamline::Sizes::Current();
		const auto& jitter = globals::features::upscaling.jitter;
		a_consts = {};
		a_consts.cameraAspectRatio = static_cast<float>(sizes.displayWidth) / static_cast<float>(sizes.displayHeight);
		a_consts.cameraFOV = Util::GetVerticalFOVRad();
		a_consts.cameraNear = Snapshot::Core().cameraNear;
		a_consts.cameraFar = Snapshot::Core().cameraFar;

		auto viewMatrix = Snapshot::FrameCamera::Main().GetCameraViewInverse().Transpose();
		auto cameraViewToClip = Snapshot::FrameCamera::Main().GetCameraProjUnjittered().Transpose();

		a_consts.cameraMotionIncluded = sl::Boolean::eTrue;
		a_consts.cameraPinholeOffset = { 0.f, 0.f };
		a_consts.cameraRight = { viewMatrix._11, viewMatrix._12, viewMatrix._13 };
		a_consts.cameraUp = { viewMatrix._21, viewMatrix._22, viewMatrix._23 };
		a_consts.cameraFwd = { viewMatrix._31, viewMatrix._32, viewMatrix._33 };
		const auto cameraPosAdjust = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
		a_consts.cameraPos = *reinterpret_cast<const sl::float3*>(&cameraPosAdjust);
		a_consts.cameraViewToClip = *reinterpret_cast<const sl::float4x4*>(&cameraViewToClip);
		a_consts.depthInverted = sl::Boolean::eFalse;

		sl::recalculateCameraMatrices(a_consts);

		// Translate between the current and previous camera-relative origins before reprojection.
		// Streamline applies jitter separately, so both matrices remain unjittered.
		Matrix curVP = Snapshot::FrameCamera::Main().GetCameraViewProjUnjittered().Transpose();
		Matrix prevVP = Snapshot::FrameCamera::Main().GetCameraPreviousViewProjUnjittered().Transpose();
		const auto& posAdj = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
		const auto& prevPosAdj = Snapshot::FrameCamera::Main().GetCameraPreviousPosAdjust();
		Matrix camDelta = Matrix::CreateTranslation(posAdj.x - prevPosAdj.x, posAdj.y - prevPosAdj.y, posAdj.z - prevPosAdj.z);
		a_consts.reset = a_reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		Matrix clipToPrevClip = curVP.Invert() * camDelta * prevVP;
		Matrix prevClipToClip = clipToPrevClip.Invert();

		// Matrix::Invert() yields NaN/inf when the source is singular, which the cached view-projection
		// is on transient frames -- a camera cut, a menu, the frame after a load. Feeding Streamline
		// valid constants every frame matters more than describing the motion of a frame whose
		// matrices do not exist yet, so substitute identity below rather than skipping the evaluate.
		if (!cs_IsFiniteMatrix(clipToPrevClip) || !cs_IsFiniteMatrix(prevClipToClip)) {
			// Substitute identity -- "no camera motion this frame" -- rather than feeding Streamline NaN.
			// Deliberately NOT a temporal reset: a reset wipes the upscaler's history, and doing that on
			// a transient frame costs far more (visible shimmer on hair and grass, which carry the most
			// high-frequency detail) than one frame of slightly wrong reprojection.
			clipToPrevClip = Matrix::Identity;
			prevClipToClip = Matrix::Identity;
			static uint32_t s_singularCount = 0u;
			static uint32_t s_nextReport = 1u;
			if (++s_singularCount >= s_nextReport) {
				s_nextReport = s_singularCount * 8u;
				logger::warn("[Streamline] singular camera reprojection matrices on {} frame(s) so far", s_singularCount);
			}
		}
		a_consts.clipToPrevClip = *reinterpret_cast<const sl::float4x4*>(&clipToPrevClip);
		a_consts.prevClipToClip = *reinterpret_cast<const sl::float4x4*>(&prevClipToClip);

		a_consts.jitterOffset = { -jitter.x, -jitter.y };
		a_consts.mvecScale = { 1.0f, 1.0f };
		a_consts.motionVectors3D = sl::Boolean::eFalse;
		a_consts.motionVectorsInvalidValue = FLT_MIN;
		a_consts.orthographicProjection = sl::Boolean::eFalse;
		a_consts.motionVectorsDilated = sl::Boolean::eFalse;
		a_consts.motionVectorsJittered = sl::Boolean::eFalse;

		// Reject singular engine matrices before passing constants to Streamline.
		// The reprojection matrices are finite from here on.
		const bool matricesFinite = cs_IsFiniteMatrix(cameraViewToClip);
		const bool basisFinite = cs_AreFinite(&a_consts.cameraRight.x, 3) && cs_AreFinite(&a_consts.cameraUp.x, 3) && cs_AreFinite(&a_consts.cameraFwd.x, 3);
		const bool scalarsFinite = std::isfinite(a_consts.cameraAspectRatio) &&
		                           std::isfinite(a_consts.cameraFOV) &&
		                           std::isfinite(a_consts.cameraNear) &&
		                           std::isfinite(a_consts.cameraFar);
		static bool s_cameraDataInvalid = false;
		if (!matricesFinite || !basisFinite || !scalarsFinite) {
			if (!s_cameraDataInvalid) {
				s_cameraDataInvalid = true;
				logger::warn(
					"[Streamline] skipping evaluate: invalid camera constants "
					"(matrices={} basis={} scalars={} proj=[{},{},{},{},{},{}])",
					matricesFinite, basisFinite, scalarsFinite,
					cameraViewToClip._11, cameraViewToClip._22, cameraViewToClip._33,
					cameraViewToClip._34, cameraViewToClip._43, cameraViewToClip._44);
			}
			return false;
		}
		if (s_cameraDataInvalid) {
			s_cameraDataInvalid = false;
			logger::info("[Streamline] camera constants became valid; evaluations resumed");
		}

		return true;
	}

	/** @brief The image aspect a view of a_format uses: depth for depth formats, else colour. */
	static VkImageAspectFlags cs_ImageAspect(VkFormat a_format)
	{
		switch (a_format) {
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_X8_D24_UNORM_PACK32:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT:
		case VK_FORMAT_D16_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			return VK_IMAGE_ASPECT_DEPTH_BIT;
		default:
			return VK_IMAGE_ASPECT_COLOR_BIT;
		}
	}

	static void cs_DescribeImage(const RenderGraph::Engine::Native::ExternalImageInfo& a_info, bool a_d3d12, sl::Resource& a_resource, sl::SubresourceRange& a_range)
	{
		if (a_d3d12) {
			a_resource = sl::Resource{ sl::ResourceType::eTex2d, a_info.native, static_cast<uint32_t>(a_info.state) };
			return;
		}
		a_resource = sl::Resource{ sl::ResourceType::eTex2d, a_info.native, nullptr, reinterpret_cast<void*>(a_info.view), static_cast<uint32_t>(a_info.state) };
		a_resource.width = a_info.width;
		a_resource.height = a_info.height;
		a_resource.nativeFormat = a_info.format;
		a_resource.mipLevels = a_info.mips;
		a_resource.arrayLayers = a_info.layers;
		a_resource.usage = a_info.usage;
		a_range.aspectMask = cs_ImageAspect(static_cast<VkFormat>(a_info.format));
		a_range.baseMipLevel = 0;
		a_range.levelCount = a_info.mips;
		a_range.baseArrayLayer = 0;
		a_range.layerCount = a_info.layers;
		a_resource.next = &a_range;
	}

	ImageTags::ImageTags(std::span<const RenderGraph::Engine::Native::ExternalImageInfo> a_infos, std::span<const ImageTag> a_tags, const Streamline::Sizes& a_sizes) :
		count(static_cast<uint32_t>(a_tags.size()))
	{
		const bool d3d12 = RenderGraph::Backend::IsD3D12();
		const sl::Extent render{ 0, 0, a_sizes.renderWidth, a_sizes.renderHeight };
		const sl::Extent display{ 0, 0, a_sizes.displayWidth, a_sizes.displayHeight };
		for (std::size_t i = 0; i < a_tags.size(); ++i) {
			cs_DescribeImage(a_infos[i], d3d12, resources[i], ranges[i]);
			tags[i] = sl::ResourceTag{ &resources[i], a_tags[i].type, a_tags[i].lifecycle, a_tags[i].displaySized ? &display : &render };
		}
	}

	sl::Result ImageTags::Set(const sl::FrameToken& a_token, const sl::ViewportHandle& a_viewport, void* a_list) const
	{
		return g_sl.slSetTagForFrame(a_token, a_viewport, tags.data(), count, static_cast<sl::CommandBuffer*>(a_list));
	}

	/**
	 * @brief Sets one evaluate's SDK options (mode, output size, pre-exposure), built from its frame's values. Called right before the
	 * evaluate records, so a later frame's options never replace this frame's first.
	 */
	using cs_SetOptions = std::function<sl::Result()>;

	/**
	 * @brief The frame's constants now, then the tags and the evaluate in the post stage's pass (UpscalingPasses::QueueEvaluate), on the
	 * thread that records it. An evaluate the SDK refuses is logged there, and the frame's output is the previous one. a_result: the
	 * result the caller logs.
	 */
	static Streamline::EvaluationResult cs_EvaluateAsPass(UpscalerMemory::Kind a_kind, uint32_t a_qualityMode, const Streamline::Sizes& a_sizes, cs_SetOptions a_options,
		sl::Result& a_result)
	{
		using Evaluation = Streamline::EvaluationResult;
		using RenderGraph::Engine::Native::ExternalImageInfo;
		// A skipped evaluate leaves the frame without an upscaled image: kMAIN keeps the render-size one. Each is logged, up to a bound.
		const auto skip = [&](const char* a_why) {
			static std::atomic<std::uint32_t> s_logged{ 0 };
			if (s_logged.fetch_add(1, std::memory_order_relaxed) < 64)
				logger::warn("[Streamline] render frame {} (Streamline frame {}): the evaluate is skipped: {}", Snapshot::Render().frame,
					g_sl.renderFrameId.load(std::memory_order_acquire), a_why);
			return Evaluation::kSkipped;
		};
		sl::FrameToken* token = RenderFrameToken();
		if (!token)
			return skip("no frame token for the render frame's id");
		static uint32_t s_evalFrame = UINT32_MAX;
		const uint32_t frame = g_sl.renderFrameId.load(std::memory_order_acquire);
		if (s_evalFrame == frame)
			return skip("the viewport already evaluated this frame id");
		const auto feature = SdkOf(a_kind).feature;
		// Every way out below without a recorded evaluate lets the order go unserved, so the next evaluate resets instead.
		const auto reset = g_upscalerHistory.Next({ static_cast<uint32_t>(feature), a_qualityMode, a_sizes.displayWidth, a_sizes.displayHeight }, globals::state->HistoryBreaks());
		sl::Constants consts;
		if (!cs_BuildConstants(consts, reset != nullptr))
			return skip("the constants could not be built");
		const sl::ViewportHandle viewport = g_sl.viewport;
		a_result = g_sl.slSetConstants(consts, *token, viewport);
		if (a_result != sl::Result::eOk) {
			NoteRefused(a_kind, "slSetConstants", a_result);
			return Evaluation::kFailed;
		}
		g_viewport0ConstantsFrame.store(frame, std::memory_order_release);

		// Runs later, in the evaluate pass's Record: everything it uses is captured by value. The token stays valid: Streamline keeps a
		// ring of them, and the pass records within the frames in flight. The options too are this frame's, set where it records.
		const auto evaluate = [=](void* a_list, std::span<const ExternalImageInfo> a_infos) {
			if (const sl::Result optionsRes = a_options(); optionsRes != sl::Result::eOk) {
				NoteRefused(a_kind, "setting its options", optionsRes);
				return false;
			}
			static constexpr std::array<ImageTag, UpscalingPasses::kEvaluateImages> kTags{ {
				{ sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate },
				{ sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, true },
				{ sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate },
				{ sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate },
				{ sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate },
				{ sl::kBufferTypeTransparencyHint, sl::ResourceLifecycle::eValidUntilEvaluate },
			} };
			// Only FSR reads the transparency mask, the last tag. DLSS documents its own as unused, and sl.dlss takes that image from an
			// undefined layout on Vulkan, which may discard it.
			const ImageTags tags(a_infos, std::span(kTags).first(a_kind == UpscalerMemory::Kind::FSR ? kTags.size() : kTags.size() - 1), a_sizes);
			if (const sl::Result tagRes = tags.Set(*token, viewport, a_list); tagRes != sl::Result::eOk) {
				NoteRefused(a_kind, "slSetTagForFrame", tagRes);
				return false;
			}
			const sl::BaseStructure* inputs[] = { &viewport };
			const sl::Result evalRes = g_sl.slEvaluateFeature(feature, *token, inputs, static_cast<uint32_t>(std::size(inputs)), static_cast<sl::CommandBuffer*>(a_list));
			if (evalRes != sl::Result::eOk && evalRes != sl::Result::eWarnOutOfVRAM) {
				NoteRefused(a_kind, "slEvaluateFeature", evalRes);
				return false;
			}
			if (const auto refused = Refusals(a_kind).Accepted())
				logger::info("[Streamline] {} works again after {} refused frames", SdkOf(a_kind).name, refused);
			if (reset)
				reset->Served();
			return true;
		};
		// The pass keeps its work until the GPU is done with the list, and with it the upscaler's use.
		auto record = [evaluate, use = Memory().Hold(a_kind)](void* a_list, std::span<const ExternalImageInfo> a_infos) {
			return use->Record([&] { return evaluate(a_list, a_infos); });
		};
		const auto label = fmt::format("Streamline {}", SdkOf(a_kind).name);
		if (!UpscalingPasses::Get().QueueEvaluate(label, std::move(record))) {
			static std::once_flag logged;
			std::call_once(logged, [&] { logger::error("[Streamline] {}: the evaluate pass cannot run (Upscaling's graph path or its inputs are missing); skipped (logged once)", label); });
			a_result = sl::Result::eErrorNotInitialized;
			return Evaluation::kFailed;
		}
		s_evalFrame = frame;
		return Evaluation::kReady;
	}

	/** @brief cs_EvaluateAsPass, with its result logged when it or the widths changed. */
	static Streamline::EvaluationResult cs_Evaluate(UpscalerMemory::Kind a_kind, uint32_t a_qualityMode, const Streamline::Sizes& a_sizes, cs_SetOptions a_options)
	{
		sl::Result result = sl::Result::eOk;
		const auto evaluation = cs_EvaluateAsPass(a_kind, a_qualityMode, a_sizes, std::move(a_options), result);

		static std::array<std::pair<sl::Result, uint32_t>, kUpscalers.size()> s_logged;
		const std::pair now{ result, (a_sizes.renderWidth << 16) | (a_sizes.displayWidth & 0xFFFF) };
		if (std::exchange(s_logged[static_cast<std::size_t>(a_kind)], now) != now)
			logger::info("[Streamline] {} evaluate result={} render={}x{} output={}x{}", SdkOf(a_kind).name,
				static_cast<int>(result), a_sizes.renderWidth, a_sizes.renderHeight, a_sizes.displayWidth, a_sizes.displayHeight);
		return evaluation;
	}
}  // namespace StreamlineDetail

void Streamline::NoteWorldWithoutUpscaler()
{
	g_upscalerHistory.Stale();
}

void Streamline::FreeUnusedUpscalers(std::optional<UpscalerMemory::Kind> a_running)
{
	if (!g_sl.slFreeResources)
		return;
	auto& memory = Memory();
	memory.KeepOnly(a_running);
	// On the submission thread, which also makes the presents: DLSS-G runs in those, and Streamline frees an upscaler's old size there too.
	memory.TakeEnded([](UpscalerMemory::Kind a_kind, std::uint64_t a_use) {
		RenderGraphRuntime::Get().QueueOnSubmitThread([a_kind, a_use] {
			ZoneScopedN("CS.Upscaling.FreeUpscaler");
			Memory().Free(a_kind, a_use, [a_kind] { FreeUpscaler(a_kind); });
		});
	});
}

Streamline::EvaluationResult Streamline::EvaluateDLSS(uint32_t a_qualityMode, uint32_t a_preset)
{
	if (!initialized || !featureDLSS)
		return EvaluationResult::kFailed;
	const auto sizes = Sizes::Current();
	// Minimizing the window shrinks the engine's targets to 8x8, which NGX rejects (eErrorNGXFailed).
	if (std::min({ sizes.renderWidth, sizes.renderHeight, sizes.displayWidth, sizes.displayHeight }) < 16u)
		return EvaluationResult::kSkipped;

	sl::DLSSOptions options{};
	options.mode = ModeOf<sl::DLSSMode>({ sl::DLSSMode::eDLAA, sl::DLSSMode::eMaxQuality, sl::DLSSMode::eBalanced, sl::DLSSMode::eMaxPerformance, sl::DLSSMode::eUltraPerformance }, a_qualityMode);
	options.outputWidth = sizes.displayWidth;
	options.outputHeight = sizes.displayHeight;
	// The scene chain is always FP16 HDR.
	options.colorBuffersHDR = sl::Boolean::eTrue;
	options.useAutoExposure = sl::Boolean::eTrue;
	options.preExposure = globals::state->preExposure;

	const auto setPresets = [&](sl::DLSSPreset a_native, sl::DLSSPreset a_upscaled, sl::DLSSPreset a_ultraPerformance) {
		options.dlaaPreset = a_native;
		options.ultraQualityPreset = a_native;
		options.qualityPreset = a_upscaled;
		options.balancedPreset = a_upscaled;
		options.performancePreset = a_upscaled;
		options.ultraPerformancePreset = a_ultraPerformance;
	};
	// The menu's model preset (Upscaling::Settings::presetDLSS) for every quality mode, or for its Default the recommended ones for
	// the detected NVIDIA architecture. sl.dlss makes its feature again when a preset changes.
	constexpr std::array kChosenPresets{ sl::DLSSPreset::ePresetJ, sl::DLSSPreset::ePresetK, sl::DLSSPreset::ePresetL, sl::DLSSPreset::ePresetM };
	if (a_preset >= 1 && a_preset <= kChosenPresets.size()) {
		const auto preset = kChosenPresets[a_preset - 1];
		setPresets(preset, preset, preset);
	} else if (isRTXBelow40Series) {
		setPresets(sl::DLSSPreset::ePresetJ, sl::DLSSPreset::ePresetJ, sl::DLSSPreset::ePresetM);
	} else if (isNvidiaGPU) {
		setPresets(sl::DLSSPreset::ePresetJ, sl::DLSSPreset::ePresetM, sl::DLSSPreset::ePresetL);
	}

	static uint32_t s_loggedPreset = UINT32_MAX;
	if (std::exchange(s_loggedPreset, a_preset) != a_preset)
		logger::info("[Streamline] DLSS presets set (mode {}, setting {}): quality={} (RTX40+={} below40={})",
			static_cast<int>(options.mode), a_preset, static_cast<int>(options.qualityPreset),
			isNvidiaGPU && !isRTXBelow40Series, isRTXBelow40Series);

	return cs_Evaluate(UpscalerMemory::Kind::DLSS, a_qualityMode, sizes, [options] { return g_sl.slDLSSSetOptions(g_sl.viewport, options); });
}

Streamline::EvaluationResult Streamline::EvaluateXeSS(uint32_t a_qualityMode)
{
	if (!initialized || !featureXeSS)
		return EvaluationResult::kFailed;

	const auto sizes = Sizes::Current();
	sl::XeSSOptions options{};
	options.mode = ModeOf<sl::XeSSMode>({ sl::XeSSMode::eNativeAA, sl::XeSSMode::eQuality, sl::XeSSMode::eBalanced, sl::XeSSMode::ePerformance, sl::XeSSMode::eUltraPerformance }, a_qualityMode);
	options.outputWidth = sizes.displayWidth;
	options.outputHeight = sizes.displayHeight;
	options.colorBuffersHDR = sl::Boolean::eTrue;
	// The input color is pre-exposed. The plugin gives XeSS its inverse as the exposure multiplier, as Intel's guide asks.
	options.preExposure = globals::state->preExposure;
	return cs_Evaluate(UpscalerMemory::Kind::XeSS, a_qualityMode, sizes, [options] { return g_sl.slXeSSSetOptions(g_sl.viewport, options); });
}

Streamline::EvaluationResult Streamline::EvaluateFSR(uint32_t a_qualityMode, float a_sharpness)
{
	if (!initialized || !featureFSR)
		return EvaluationResult::kFailed;

	const auto sizes = Sizes::Current();
	sl::FSROptions options{};
	options.mode = ModeOf<sl::FSRMode>({ sl::FSRMode::eNativeAA, sl::FSRMode::eMaxQuality, sl::FSRMode::eBalanced, sl::FSRMode::eMaxPerformance, sl::FSRMode::eUltraPerformance }, a_qualityMode);
	options.outputWidth = sizes.displayWidth;
	options.outputHeight = sizes.displayHeight;
	options.sharpness = a_sharpness;
	options.colorBuffersHDR = sl::Boolean::eTrue;
	options.preExposure = globals::state->preExposure;
	return cs_Evaluate(UpscalerMemory::Kind::FSR, a_qualityMode, sizes, [options] { return g_sl.slFSRSetOptions(g_sl.viewport, options); });
}
