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
#include "UpscalerMemory.h"
#include "UpscalingPasses.h"

#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <span>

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

	sl::Feature FeatureOf(UpscalerMemory::Kind a_kind)
	{
		return a_kind == UpscalerMemory::Kind::DLSS ? sl::kFeatureDLSS : a_kind == UpscalerMemory::Kind::XeSS ? sl::kFeatureXeSS :
		                                                                                                        sl::kFeatureFSR;
	}

	UpscalerMemory::Kind KindOf(sl::Feature a_feature)
	{
		return a_feature == sl::kFeatureDLSS ? UpscalerMemory::Kind::DLSS : a_feature == sl::kFeatureXeSS ? UpscalerMemory::Kind::XeSS :
		                                                                                                    UpscalerMemory::Kind::FSR;
	}

	const char* NameOf(UpscalerMemory::Kind a_kind)
	{
		return a_kind == UpscalerMemory::Kind::DLSS ? "DLSS" : a_kind == UpscalerMemory::Kind::XeSS ? "XeSS" :
		                                                                                              "FSR";
	}

	/** @brief What was logged about an upscaler's refused frames. Never destroyed: a late recording may use it while the process ends. */
	Util::RefusalLog& Refusals(UpscalerMemory::Kind a_kind)
	{
		static auto* logs = new std::array<Util::RefusalLog, static_cast<std::size_t>(UpscalerMemory::Kind::Count)>;
		return (*logs)[static_cast<std::size_t>(a_kind)];
	}

	/** @brief One of the frame's calls to an upscaler failed. A driver or a card that cannot run it fails in every frame. */
	void NoteRefused(sl::Feature a_feature, const char* a_call, sl::Result a_result)
	{
		const auto kind = KindOf(a_feature);
		const auto cause = fmt::format("{} failed (result {})", a_call, static_cast<int>(a_result));
		if (Refusals(kind).Refused(cause))
			logger::error("[Streamline] {}: {}. Frames have no newly upscaled picture while this lasts (logged once)", NameOf(kind), cause);
	}

	/** @brief Frees what an upscaler made for its viewport. Frame generation's plugins have features of their own, which this leaves alone. */
	void FreeUpscaler(UpscalerMemory::Kind a_kind)
	{
		const char* name = NameOf(a_kind);
		const sl::Result result = g_sl.slFreeResources(FeatureOf(a_kind), g_sl.viewport);
		if (result == sl::Result::eOk)
			logger::info("[Streamline] {} was switched off and the GPU is done with it: its memory is freed", name);
		else if (result == sl::Result::eErrorMissingOrInvalidAPI)
			logger::info("[Streamline] {} was switched off, but its plugin cannot free its memory before the game closes", name);
		else
			logger::warn("[Streamline] {} was switched off, but its memory could not be freed (result {})", name, static_cast<int>(result));
	}
}

// Returns false until the engine camera matrices are finite and invertible.
static bool cs_IsFiniteMatrix(const Matrix& a_matrix)
{
	return std::isfinite(a_matrix._11) && std::isfinite(a_matrix._12) &&
	       std::isfinite(a_matrix._13) && std::isfinite(a_matrix._14) &&
	       std::isfinite(a_matrix._21) && std::isfinite(a_matrix._22) &&
	       std::isfinite(a_matrix._23) && std::isfinite(a_matrix._24) &&
	       std::isfinite(a_matrix._31) && std::isfinite(a_matrix._32) &&
	       std::isfinite(a_matrix._33) && std::isfinite(a_matrix._34) &&
	       std::isfinite(a_matrix._41) && std::isfinite(a_matrix._42) &&
	       std::isfinite(a_matrix._43) && std::isfinite(a_matrix._44);
}

namespace StreamlineDetail
{
	bool cs_BuildConstants(sl::Constants& a_consts, uint32_t a_outputWidth, uint32_t a_outputHeight,
		float a_jitterX, float a_jitterY, bool a_reset)
	{
		a_consts = {};
		a_consts.cameraAspectRatio = static_cast<float>(a_outputWidth) / static_cast<float>(a_outputHeight);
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
		const bool reprojectionFinite = cs_IsFiniteMatrix(clipToPrevClip) && cs_IsFiniteMatrix(prevClipToClip);
		if (!reprojectionFinite) {
			// Substitute identity -- "no camera motion this frame" -- rather than feeding Streamline NaN.
			// Deliberately NOT a temporal reset: a reset wipes the upscaler's history, and doing that on
			// a transient frame costs far more (visible shimmer on hair and grass, which carry the most
			// high-frequency detail) than one frame of slightly wrong reprojection.
			clipToPrevClip = Matrix::Identity;
			prevClipToClip = Matrix::Identity;
			{
				static uint32_t s_singularCount = 0u;
				static uint32_t s_nextReport = 1u;
				if (++s_singularCount >= s_nextReport) {
					s_nextReport = s_singularCount * 8u;
					logger::warn("[Streamline] singular camera reprojection matrices on {} frame(s) so far", s_singularCount);
				}
			}
		}
		a_consts.clipToPrevClip = *reinterpret_cast<const sl::float4x4*>(&clipToPrevClip);
		a_consts.prevClipToClip = *reinterpret_cast<const sl::float4x4*>(&prevClipToClip);

		a_consts.jitterOffset = { -a_jitterX, -a_jitterY };
		a_consts.mvecScale = { 1.0f, 1.0f };
		a_consts.motionVectors3D = sl::Boolean::eFalse;
		a_consts.motionVectorsInvalidValue = FLT_MIN;
		a_consts.orthographicProjection = sl::Boolean::eFalse;
		a_consts.motionVectorsDilated = sl::Boolean::eFalse;
		a_consts.motionVectorsJittered = sl::Boolean::eFalse;

		// Reject singular engine matrices before passing constants to Streamline.
		const bool matricesFinite = cs_IsFiniteMatrix(cameraViewToClip) &&
		                            cs_IsFiniteMatrix(clipToPrevClip) &&
		                            cs_IsFiniteMatrix(prevClipToClip);
		const bool basisFinite = std::isfinite(a_consts.cameraRight.x) &&
		                         std::isfinite(a_consts.cameraRight.y) &&
		                         std::isfinite(a_consts.cameraRight.z) &&
		                         std::isfinite(a_consts.cameraUp.x) &&
		                         std::isfinite(a_consts.cameraUp.y) &&
		                         std::isfinite(a_consts.cameraUp.z) &&
		                         std::isfinite(a_consts.cameraFwd.x) &&
		                         std::isfinite(a_consts.cameraFwd.y) &&
		                         std::isfinite(a_consts.cameraFwd.z);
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
}  // namespace StreamlineDetail

namespace StreamlineDetail
{
	VkImageAspectFlags cs_ImageAspect(VkFormat a_format)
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

	/**
 * @brief The evaluate as the post stage's pass: the frame's constants now, then the tags and the evaluate as the evaluate pass at the
 * Upscale anchor (UpscalingPasses::QueueEvaluate), which records them on its own command list in the post stage, on the thread that
 * records it. The images are the pass's: kMAIN in, kMAIN's depth and the motion vectors, each in the common state, and out the
 * display colour. The result is known only when the pass records: an evaluate the SDK refuses is logged there, and this frame's
 * output is the previous one.
 */
	sl::Result cs_EvaluateFeatureAsPass(sl::Feature a_feature, const sl::ViewportHandle& a_viewport,
		uint32_t a_renderWidth, uint32_t a_renderHeight, uint32_t a_outputWidth, uint32_t a_outputHeight, uint32_t a_qualityMode,
		float a_jitterX, float a_jitterY, bool& a_outputReady, bool& a_skipped, cs_SetOptions a_options)
	{
		using RenderGraph::Engine::Native::ExternalImageInfo;
		// A skipped evaluate leaves the frame without an upscaled image: kMAIN keeps the render-size one. Each is logged, up to a bound.
		const auto skip = [&](const char* a_why) {
			static std::atomic<std::uint32_t> s_logged{ 0 };
			if (s_logged.fetch_add(1, std::memory_order_relaxed) < 64)
				logger::warn("[Streamline] render frame {} (Streamline frame {}): the evaluate is skipped: {}", Snapshot::Render().frame,
					g_sl.renderFrameId.load(std::memory_order_acquire), a_why);
			a_skipped = true;
			return sl::Result::eOk;
		};
		sl::FrameToken* token = RenderFrameToken();
		if (!token)
			return skip("no frame token for the render frame's id");
		static uint32_t s_evalFrameByVp[2] = { UINT32_MAX, UINT32_MAX };
		const uint32_t vpId = a_viewport;
		const uint32_t frame = g_sl.renderFrameId.load(std::memory_order_acquire);
		if (vpId < 2 && s_evalFrameByVp[vpId] == frame)
			return skip("the viewport already evaluated this frame id");
		// Every way out below without a recorded evaluate lets the order go unserved, so the next evaluate resets instead.
		const auto reset = g_upscalerHistory.Next({ static_cast<uint32_t>(a_feature), a_qualityMode, a_outputWidth, a_outputHeight }, globals::state->HistoryBreaks());
		sl::Constants consts;
		if (!cs_BuildConstants(consts, a_outputWidth, a_outputHeight, a_jitterX, a_jitterY, reset != nullptr))
			return skip("the constants could not be built");
		if (const sl::Result constantsRes = g_sl.slSetConstants(consts, *token, a_viewport); constantsRes != sl::Result::eOk) {
			NoteRefused(a_feature, "slSetConstants", constantsRes);
			return constantsRes;
		}
		if (vpId == 0)
			g_viewport0ConstantsFrame.store(frame, std::memory_order_release);

		const bool d3d12 = RenderGraph::Backend::IsD3D12();
		const sl::ViewportHandle viewport = a_viewport;
		const char* label = a_feature == sl::kFeatureDLSS ? "Streamline DLSS" : a_feature == sl::kFeatureXeSS ? "Streamline XeSS" :
		                                                                                                        "Streamline FSR";
		// Runs later, in the evaluate pass's Record: everything it uses is captured by value. The token stays valid: Streamline keeps a
		// ring of them, and the pass records within the frames in flight. The options too are this frame's, set where it records.
		const auto evaluate = [=](void* a_list, std::span<const ExternalImageInfo> a_infos) {
			if (a_options) {
				if (const sl::Result optionsRes = a_options(); optionsRes != sl::Result::eOk) {
					NoteRefused(a_feature, "setting its options", optionsRes);
					return false;
				}
			}
			std::array<sl::Resource, UpscalingPasses::kEvaluateImages> resources{};
			std::array<sl::SubresourceRange, UpscalingPasses::kEvaluateImages> ranges{};
			for (std::size_t i = 0; i < a_infos.size() && i < resources.size(); ++i) {
				const auto& info = a_infos[i];
				if (d3d12) {
					resources[i] = sl::Resource{ sl::ResourceType::eTex2d, info.native, static_cast<uint32_t>(info.state) };
				} else {
					resources[i] = sl::Resource{ sl::ResourceType::eTex2d, info.native, nullptr, reinterpret_cast<void*>(info.view), static_cast<uint32_t>(info.state) };
					resources[i].width = info.width;
					resources[i].height = info.height;
					resources[i].nativeFormat = info.format;
					resources[i].mipLevels = info.mips;
					resources[i].arrayLayers = info.layers;
					resources[i].usage = info.usage;
					ranges[i].aspectMask = cs_ImageAspect(static_cast<VkFormat>(info.format));
					ranges[i].baseMipLevel = 0;
					ranges[i].levelCount = info.mips;
					ranges[i].baseArrayLayer = 0;
					ranges[i].layerCount = info.layers;
					resources[i].next = &ranges[i];
				}
			}
			sl::Extent renderExtent{ 0, 0, a_renderWidth, a_renderHeight };
			sl::Extent outputExtent{ 0, 0, a_outputWidth, a_outputHeight };
			std::array<sl::ResourceTag, UpscalingPasses::kEvaluateImages> tags{
				sl::ResourceTag{ &resources[0], sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent },
				sl::ResourceTag{ &resources[1], sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &outputExtent },
				sl::ResourceTag{ &resources[2], sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent },
				sl::ResourceTag{ &resources[3], sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent },
				sl::ResourceTag{ &resources[4], sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent },
				sl::ResourceTag{ &resources[5], sl::kBufferTypeTransparencyHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExtent }
			};
			// Only FSR reads the transparency mask, the last tag. DLSS documents its own as unused, and sl.dlss takes that image from an
			// undefined layout on Vulkan, which may discard it.
			const auto tagCount = static_cast<uint32_t>(a_feature == sl::kFeatureFSR ? tags.size() : tags.size() - 1);
			auto* commandBuffer = static_cast<sl::CommandBuffer*>(a_list);
			if (const sl::Result tagRes = g_sl.slSetTagForFrame(*token, viewport, tags.data(), tagCount, commandBuffer); tagRes != sl::Result::eOk) {
				NoteRefused(a_feature, "slSetTagForFrame", tagRes);
				return false;
			}
			const sl::BaseStructure* inputs[] = { &viewport };
			const sl::Result evalRes = g_sl.slEvaluateFeature(a_feature, *token, inputs, static_cast<uint32_t>(std::size(inputs)), commandBuffer);
			if (evalRes != sl::Result::eOk && evalRes != sl::Result::eWarnOutOfVRAM) {
				NoteRefused(a_feature, "slEvaluateFeature", evalRes);
				return false;
			}
			if (const auto refused = Refusals(KindOf(a_feature)).Accepted())
				logger::info("[Streamline] {} works again after {} refused frames", NameOf(KindOf(a_feature)), refused);
			if (reset)
				reset->Served();
			return true;
		};
		// The pass keeps its work until the GPU is done with the list, and with it the upscaler's use.
		auto record = [evaluate, use = Memory().Hold(KindOf(a_feature))](void* a_list, std::span<const ExternalImageInfo> a_infos) {
			return use->Record([&] { return evaluate(a_list, a_infos); });
		};
		if (!UpscalingPasses::Get().QueueEvaluate(label, std::move(record))) {
			static std::once_flag logged;
			std::call_once(logged, [label] { logger::error("[Streamline] {}: the evaluate pass cannot run (Upscaling's graph path or its inputs are missing); skipped (logged once)", label); });
			return sl::Result::eErrorNotInitialized;
		}
		a_outputReady = true;
		if (vpId < 2)
			s_evalFrameByVp[vpId] = frame;
		return sl::Result::eOk;
	}
}  // namespace StreamlineDetail

static Streamline::EvaluationResult cs_ClassifyEvaluation(
	sl::Result a_result, bool a_outputReady, bool a_skipped)
{
	if (a_result != sl::Result::eOk)
		return Streamline::EvaluationResult::kFailed;
	if (a_outputReady)
		return Streamline::EvaluationResult::kReady;
	return a_skipped ? Streamline::EvaluationResult::kSkipped : Streamline::EvaluationResult::kFailed;
}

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

Streamline::EvaluationResult Streamline::EvaluateDLSS(uint32_t a_renderWidth, uint32_t a_renderHeight,
	uint32_t a_outputWidth, uint32_t a_outputHeight,
	uint32_t a_qualityMode, uint32_t a_preset,
	float a_jitterX, float a_jitterY)
{
	bool outputReady = false;
	bool evaluationSkipped = false;
	EvaluationResult result = EvaluationResult::kFailed;
	if (!initialized || !featureDLSS)
		return result;
	// Minimizing the window shrinks the engine's targets to 8x8, which NGX rejects (eErrorNGXFailed).
	if (std::min({ a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight }) < 16u)
		return EvaluationResult::kSkipped;

	sl::DLSSMode dlssMode = sl::DLSSMode::eMaxQuality;
	switch (a_qualityMode) {
	case 0:
		dlssMode = sl::DLSSMode::eDLAA;
		break;
	case 1:
		dlssMode = sl::DLSSMode::eMaxQuality;
		break;
	case 2:
		dlssMode = sl::DLSSMode::eBalanced;
		break;
	case 3:
		dlssMode = sl::DLSSMode::eMaxPerformance;
		break;
	case 4:
		dlssMode = sl::DLSSMode::eUltraPerformance;
		break;
	default:
		dlssMode = sl::DLSSMode::eMaxQuality;
		break;
	}

	sl::DLSSOptions options{};
	options.mode = dlssMode;
	options.outputWidth = a_outputWidth;
	options.outputHeight = a_outputHeight;
	// The scene chain is always FP16 HDR.
	options.colorBuffersHDR = sl::Boolean::eTrue;
	options.useAutoExposure = sl::Boolean::eTrue;
	options.preExposure = globals::state->preExposure;

	// The menu's model preset (Upscaling::Settings::presetDLSS) for every quality mode, or for its Default the recommended ones for
	// the detected NVIDIA architecture. sl.dlss makes its feature again when a preset changes.
	constexpr std::array kChosenPresets{ sl::DLSSPreset::ePresetJ, sl::DLSSPreset::ePresetK, sl::DLSSPreset::ePresetL, sl::DLSSPreset::ePresetM };
	if (a_preset >= 1 && a_preset <= kChosenPresets.size()) {
		const auto preset = kChosenPresets[a_preset - 1];
		options.dlaaPreset = preset;
		options.ultraQualityPreset = preset;
		options.qualityPreset = preset;
		options.balancedPreset = preset;
		options.performancePreset = preset;
		options.ultraPerformancePreset = preset;
	} else if (isRTXBelow40Series) {
		options.dlaaPreset = sl::DLSSPreset::ePresetJ;
		options.ultraQualityPreset = sl::DLSSPreset::ePresetJ;
		options.qualityPreset = sl::DLSSPreset::ePresetJ;
		options.balancedPreset = sl::DLSSPreset::ePresetJ;
		options.performancePreset = sl::DLSSPreset::ePresetJ;
		options.ultraPerformancePreset = sl::DLSSPreset::ePresetM;
	} else if (isNvidiaGPU) {
		options.dlaaPreset = sl::DLSSPreset::ePresetJ;
		options.ultraQualityPreset = sl::DLSSPreset::ePresetJ;
		options.qualityPreset = sl::DLSSPreset::ePresetM;
		options.balancedPreset = sl::DLSSPreset::ePresetM;
		options.performancePreset = sl::DLSSPreset::ePresetM;
		options.ultraPerformancePreset = sl::DLSSPreset::ePresetL;
	}

	static uint32_t s_loggedPreset = UINT32_MAX;
	if (s_loggedPreset != a_preset) {
		s_loggedPreset = a_preset;
		logger::info("[Streamline] DLSS presets set (mode {}, setting {}): quality={} (RTX40+={} below40={})",
			static_cast<int>(dlssMode), a_preset, static_cast<int>(options.qualityPreset),
			isNvidiaGPU && !isRTXBelow40Series, isRTXBelow40Series);
	}

	// Set where the evaluate records, with this frame's values (the pre-exposure read above, the caller's mode and output size).
	const sl::ViewportHandle viewport = g_sl.viewport;
	const cs_SetOptions setOptions = [viewport, options] { return g_sl.slDLSSSetOptions(viewport, options); };

	const sl::Result evalRes = cs_EvaluateFeatureAsPass(sl::kFeatureDLSS, g_sl.viewport,
		a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight, a_qualityMode, a_jitterX, a_jitterY,
		outputReady, evaluationSkipped, setOptions);
	result = cs_ClassifyEvaluation(evalRes, outputReady, evaluationSkipped);

	static sl::Result s_loggedRes = sl::Result::eErrorNotInitialized;
	static uint32_t s_loggedDims = 0;
	const uint32_t dims = (a_renderWidth << 16) | (a_outputWidth & 0xFFFF);
	if (evalRes != s_loggedRes || dims != s_loggedDims) {
		s_loggedRes = evalRes;
		s_loggedDims = dims;
		logger::info("[Streamline] DLSS evaluate result={} render={}x{} output={}x{}",
			static_cast<int>(evalRes), a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight);
	}
	return result;
}

Streamline::EvaluationResult Streamline::EvaluateXeSS(uint32_t a_renderWidth, uint32_t a_renderHeight,
	uint32_t a_outputWidth, uint32_t a_outputHeight,
	uint32_t a_qualityMode,
	float a_jitterX, float a_jitterY)
{
	bool outputReady = false;
	bool evaluationSkipped = false;
	EvaluationResult result = EvaluationResult::kFailed;
	if (!initialized || !featureXeSS)
		return result;

	sl::XeSSMode xessMode = sl::XeSSMode::eQuality;
	switch (a_qualityMode) {
	case 0:
		xessMode = sl::XeSSMode::eNativeAA;
		break;
	case 1:
		xessMode = sl::XeSSMode::eQuality;
		break;
	case 2:
		xessMode = sl::XeSSMode::eBalanced;
		break;
	case 3:
		xessMode = sl::XeSSMode::ePerformance;
		break;
	case 4:
		xessMode = sl::XeSSMode::eUltraPerformance;
		break;
	}

	sl::XeSSOptions xessOpts{};
	xessOpts.mode = xessMode;
	xessOpts.outputWidth = a_outputWidth;
	xessOpts.outputHeight = a_outputHeight;
	xessOpts.colorBuffersHDR = sl::Boolean::eTrue;
	// The input color is pre-exposed. The plugin gives XeSS its inverse as the exposure multiplier, as Intel's guide asks.
	xessOpts.preExposure = globals::state->preExposure;
	// Set where the evaluate records, with this frame's values, as for DLSS.
	const sl::ViewportHandle viewport = g_sl.viewport;
	const cs_SetOptions setOptions = [viewport, xessOpts] { return g_sl.slXeSSSetOptions(viewport, xessOpts); };

	const sl::Result evalRes = cs_EvaluateFeatureAsPass(sl::kFeatureXeSS, g_sl.viewport,
		a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight, a_qualityMode, a_jitterX, a_jitterY,
		outputReady, evaluationSkipped, setOptions);
	result = cs_ClassifyEvaluation(evalRes, outputReady, evaluationSkipped);

	static sl::Result s_loggedRes = sl::Result::eErrorNotInitialized;
	static uint32_t s_loggedDims = 0;
	const uint32_t dims = (a_renderWidth << 16) | (a_outputWidth & 0xFFFF);
	if (evalRes != s_loggedRes || dims != s_loggedDims) {
		s_loggedRes = evalRes;
		s_loggedDims = dims;
		logger::info("[Streamline] XeSS evaluate result={} render={}x{} output={}x{}",
			static_cast<int>(evalRes), a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight);
	}
	return result;
}

Streamline::EvaluationResult Streamline::EvaluateFSR(uint32_t a_renderWidth, uint32_t a_renderHeight,
	uint32_t a_outputWidth, uint32_t a_outputHeight,
	uint32_t a_qualityMode, float a_sharpness,
	float a_jitterX, float a_jitterY)
{
	bool outputReady = false;
	bool evaluationSkipped = false;
	EvaluationResult result = EvaluationResult::kFailed;
	if (!initialized || !featureFSR)
		return result;

	sl::FSRMode fsrMode = sl::FSRMode::eMaxQuality;
	switch (a_qualityMode) {
	case 0:
		fsrMode = sl::FSRMode::eNativeAA;
		break;
	case 1:
		fsrMode = sl::FSRMode::eMaxQuality;
		break;
	case 2:
		fsrMode = sl::FSRMode::eBalanced;
		break;
	case 3:
		fsrMode = sl::FSRMode::eMaxPerformance;
		break;
	case 4:
		fsrMode = sl::FSRMode::eUltraPerformance;
		break;
	}

	sl::FSROptions fsrOpts{};
	fsrOpts.mode = fsrMode;
	fsrOpts.outputWidth = a_outputWidth;
	fsrOpts.outputHeight = a_outputHeight;
	fsrOpts.sharpness = a_sharpness;
	fsrOpts.colorBuffersHDR = sl::Boolean::eTrue;
	fsrOpts.preExposure = globals::state->preExposure;
	// Set where the evaluate records, with this frame's values, as for DLSS.
	const sl::ViewportHandle viewport = g_sl.viewport;
	const cs_SetOptions setOptions = [viewport, fsrOpts] { return g_sl.slFSRSetOptions(viewport, fsrOpts); };

	const sl::Result evalRes = cs_EvaluateFeatureAsPass(sl::kFeatureFSR, g_sl.viewport,
		a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight, a_qualityMode, a_jitterX, a_jitterY,
		outputReady, evaluationSkipped, setOptions);
	result = cs_ClassifyEvaluation(evalRes, outputReady, evaluationSkipped);

	static sl::Result s_loggedRes = sl::Result::eErrorNotInitialized;
	static uint32_t s_loggedDims = 0;
	const uint32_t dims = (a_renderWidth << 16) | (a_outputWidth & 0xFFFF);
	if (evalRes != s_loggedRes || dims != s_loggedDims) {
		s_loggedRes = evalRes;
		s_loggedDims = dims;
		logger::info("[Streamline] FSR evaluate result={} render={}x{} output={}x{}",
			static_cast<int>(evalRes), a_renderWidth, a_renderHeight, a_outputWidth, a_outputHeight);
	}
	return result;
}
