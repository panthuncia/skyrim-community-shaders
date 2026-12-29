#pragma once

// The geometry under an actor's 3D and the actor techniques (dclf-architecture.md, "Trees and actors"). Also the actor-owned entry class, the
// actors' engine events and the animation stamp (ActorRate.cpp). Features/Skins decides which skinned geometry DCLF draws.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Shadows::Sun
{
	struct SunFrame;
}

namespace DCLF::Features::Actors
{
	Api::Feature Feature();
	void InstallEngineEvents();
	// At install, before the early hooks fire.
	void NeedFadeAmounts(Api::InstallContext& a_context);
	void RegisterActorRate(Api::InstallContext& a_context);
	/** @brief A render's sun board (Native::RefitSun). The next update's animation stamp counts an actor in its cascades as in a shadow view. Render thread. */
	void PostDrawnSun(const Shadows::Sun::SunFrame& a_board);
}
