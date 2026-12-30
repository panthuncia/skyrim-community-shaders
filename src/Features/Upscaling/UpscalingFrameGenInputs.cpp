// Hands depth, motion and hudless colour (UpscalingPasses) to DLSS-G or FSR frame generation each frame.

#include "Features/Upscaling.h"
#include "Snapshot/Publication.h"

#include "Features/Upscaling/Streamline.h"
#include "RenderGraph/Native/FrameLimiter.h"
#include "RenderGraph/Native/Presentation.h"

void Upscaling::PrepareFrameGeneration(bool a_hudless)
{
	const auto& snapshot = Snapshot::Current();
	// A snapshot before the first game update (id 0) is the startup's: no gameplay yet.
	const bool gameplay = snapshot && snapshot->id != 0 && !snapshot->menus.paused && !snapshot->menus.main && !snapshot->menus.loading;
	auto* streamline = Streamline::GetSingleton();
	if (FrameGenerationMethod() == FrameGen::Method::kDLSSG) {
		// The mode goes off for a resize of the swap chain, and stays off until it is done.
		if (!RenderGraph::Engine::Native::Presentation::Get().Resizing()) {
			// The dynamic setting falls back to DLSS-G's own choice of multiplier where the GPU has no dynamic mode.
			const bool dynamic = settings.dlssgDynamic;
			const bool supported = streamline->IsDLSSGDynamicSupported();
			(void)streamline->SetDLSSGMode({ .on = true,
				.sizes = Streamline::Sizes::Current(),
				.numFrames = GetFixedDLSSGMultiplier() - 1u,
				.autoMode = dynamic && !supported,
				.dynamic = dynamic && supported,
				.dynamicTargetFps = dynamic ? static_cast<float>(GetTargetFrameRate()) : 0.0f });
		}
		if (gameplay)
			streamline->TagDLSSGResources(a_hudless);
	} else if (gameplay) {
		streamline->UpdateFSRFrameGenPacing(RenderGraph::Engine::Native::FrameLimiter::HoldsRate());
		streamline->EvaluateFSRFrameGen(a_hudless);
		streamline->CaptureFSRFrameGenState();
	} else {
		Streamline::NoteFrameGenSkip("the game is paused, or the main menu or a loading screen is open");
	}
}
