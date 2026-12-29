// Frame generation inputs for the Upscaling feature: the per-frame tagging or evaluate that hands depth, motion and hudless
// colour (UpscalingPasses) to DLSS-G or FSR frame generation.
// It is kept apart from Upscaling.cpp because it feeds frame generation, not the upscaler.

#include "Features/Upscaling.h"
#include "Snapshot/Publication.h"

#include "Features/Upscaling/FrameGenController.h"
#include "Features/Upscaling/Streamline.h"

void Upscaling::PrepareFrameGeneration(bool a_hudless)
{
	const auto& snapshot = Snapshot::Current();
	// A snapshot before the first game update (id 0) is the startup's: no gameplay yet.
	const bool gameplay = snapshot && snapshot->id != 0 && !snapshot->menus.paused && !snapshot->menus.main && !snapshot->menus.loading;
	auto* streamline = Streamline::GetSingleton();
	if (GetFrameGenMethod() == FrameGenMethod::kDLSSG) {
		FrameGen::Controller::GetSingleton()->EngageDLSSG();
		if (gameplay)
			streamline->TagDLSSGResources(a_hudless);
	} else if (gameplay) {
		streamline->EvaluateFSRFrameGen(a_hudless);
		streamline->CaptureFSRFrameGenState();
	} else {
		Streamline::NoteFrameGenSkip("the game is paused, or the main menu or a loading screen is open");
	}
}
