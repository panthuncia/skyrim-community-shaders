// Frame generation inputs for the Upscaling feature: the per-frame tagging or evaluate that hands depth, motion and hudless
// colour (UpscalingPasses) to DLSS-G or FSR frame generation.
// It is kept apart from Upscaling.cpp because it feeds frame generation, not the upscaler.

#include "Features/Upscaling.h"
#include "Snapshot/Publication.h"

#include "Features/Upscaling/FrameGenController.h"
#include "Features/Upscaling/Streamline.h"
#include "Utils/Game.h"

void Upscaling::PrepareFrameGeneration(bool a_hudless)
{
	const auto& snapshot = Snapshot::Current();
	// A snapshot before the first game update (id 0) is the startup's: no gameplay yet.
	const bool gameplay = snapshot && snapshot->id != 0 && !snapshot->menus.paused && !snapshot->menus.main && !snapshot->menus.loading;
	const auto fgMethod = GetFrameGenMethod();

	if (fgMethod == FrameGenMethod::kDLSSG) {
		FrameGen::Controller::GetSingleton()->EngageDLSSG();

		if (gameplay) {
			const auto displaySize = Util::DisplaySize();
			const auto renderSize = Util::RenderSize();
			Streamline::GetSingleton()->TagDLSSGResources(
				a_hudless,
				(uint32_t)renderSize.x, (uint32_t)renderSize.y,
				(uint32_t)displaySize.x, (uint32_t)displaySize.y, jitter.x, jitter.y);
		}
	} else if (fgMethod == FrameGenMethod::kFSR && !gameplay) {
		Streamline::NoteFrameGenSkip("the game is paused, or the main menu or a loading screen is open");
	} else if (fgMethod == FrameGenMethod::kFSR) {
		const auto displaySize = Util::DisplaySize();
		const auto renderSize = Util::RenderSize();
		(void)Streamline::GetSingleton()->EvaluateFSRFrameGen(
			a_hudless,
			(uint32_t)renderSize.x, (uint32_t)renderSize.y,
			(uint32_t)displaySize.x, (uint32_t)displaySize.y,
			jitter.x, jitter.y);
		Streamline::GetSingleton()->CaptureFSRFrameGenState();
	}
}
