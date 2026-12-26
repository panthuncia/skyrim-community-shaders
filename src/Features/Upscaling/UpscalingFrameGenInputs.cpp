// Frame generation inputs for the Upscaling feature: the hudless colour texture, its copy and
// capture, and the per-frame tagging or evaluate that hands depth, motion and hudless colour to
// DLSS-G or FSR frame generation.
// It is kept apart from Upscaling.cpp because it feeds frame generation, not the upscaler.

#include "Features/Upscaling.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Publication.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/HDRDisplay.h"
#include "Features/Upscaling/FrameGenController.h"
#include "Features/Upscaling/FramePresenter.h"
#include "Features/Upscaling/Streamline.h"
#include "Features/Upscaling/UpscalingPasses.h"
#include "State.h"
#include "Utils/Game.h"

ID3D11Texture2D* Upscaling::HudlessResource() const
{
	return UpscalingPasses::Get().Hudless();
}

bool Upscaling::CopyHudlessColor(ID3D11ShaderResourceView* a_source)
{
	// A pass of the UI stage's FrameGeneration step.
	return UpscalingPasses::Get().CopyHudless(a_source);
}

ID3D11Resource* Upscaling::CaptureHudlessColor()
{
	if (!UpscalingPasses::Get().IsActive())
		return nullptr;

	// With HDR output on, the hudless colour comes from the HDR output texture, which has the presented back buffer's 10-bit format: FFX
	// subtracts one from the other. At this point of the frame it still holds the last composite.
	auto& hdr = globals::features::hdrDisplay;
	if (hdr.loaded && hdr.IsHDREnabledForFrame()) {
		if (!hdr.outputTexture || !hdr.outputTexture->srv)
			return nullptr;
		return CopyHudlessColor(hdr.outputTexture->srv.get()) ? HudlessResource() : nullptr;
	}

	auto& fb = CS_ENGINE_READ(Renderer, CapturePoint, globals::game::renderer)->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kFRAMEBUFFER];
	if (!fb.SRV)
		return nullptr;

	return CopyHudlessColor(REX::W32::AsReal(fb.SRV)) ? HudlessResource() : nullptr;
}

void Upscaling::PrepareFrameGeneration(ID3D11Resource* a_hudlessColor)
{
	const auto& snapshot = Snapshot::Current();
	// A snapshot before the first game update (id 0) is the startup's: no gameplay yet.
	const bool gameplay = snapshot && snapshot->id != 0 && !snapshot->menus.paused && !snapshot->menus.main && !snapshot->menus.loading;
	const auto fgMethod = GetFrameGenMethod();
	if (!FrameGen::ActivePresenter().Surface().ready ||
		(fgMethod == FrameGenMethod::kFSR &&
			!FrameGen::Controller::GetSingleton()->IsFSRPresenterReady())) {
		Streamline::NoteFrameGenSkip("the presenter is not ready");
		return;
	}

	auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
	// Engine target fields can be tripwire handles: Streamline takes the wrapped objects.
	using RenderGraph::Engine::Tripwire::Unwrap;
	auto* motionTexture = Unwrap(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture);

	if (fgMethod == FrameGenMethod::kDLSSG) {
		FrameGen::Controller::GetSingleton()->EngageDLSSG();

		if (gameplay) {
			const auto displaySize = Util::DisplaySize();
			const auto renderSize = Util::RenderSize();
			auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
			auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY];
			const bool depthIsCopy = IsUpscalingActive() && depthCopy.texture;
			ID3D11Resource* fgDepth = Unwrap(depthIsCopy ? depthCopy.texture : depth.texture);

			static uint32_t s_lastTagFrame = UINT32_MAX;
			const uint32_t tagFrame = globals::state->frameCount;
			if (s_lastTagFrame != tagFrame) {
				s_lastTagFrame = tagFrame;
				Streamline::GetSingleton()->TagDLSSGResources(
					fgDepth, motionTexture, a_hudlessColor,
					(uint32_t)renderSize.x, (uint32_t)renderSize.y,
					(uint32_t)displaySize.x, (uint32_t)displaySize.y, jitter.x, jitter.y, depthIsCopy);
			}
		}
	} else if (fgMethod == FrameGenMethod::kFSR && !gameplay) {
		Streamline::NoteFrameGenSkip("the game is paused, or the main menu or a loading screen is open");
	} else if (fgMethod == FrameGenMethod::kFSR) {
		const auto displaySize = Util::DisplaySize();
		const auto renderSize = Util::RenderSize();
		auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY];
		const bool depthIsCopy = IsUpscalingActive() && depthCopy.texture;
		ID3D11Resource* fgDepth = Unwrap(depthIsCopy ? depthCopy.texture : depth.texture);
		(void)Streamline::GetSingleton()->EvaluateFSRFrameGen(
			fgDepth, motionTexture, a_hudlessColor,
			(uint32_t)renderSize.x, (uint32_t)renderSize.y,
			(uint32_t)displaySize.x, (uint32_t)displaySize.y,
			jitter.x, jitter.y, depthIsCopy);
		Streamline::GetSingleton()->CaptureFSRFrameGenState();
	}
}
