#pragma once

// DCLF draws NiParticleSystem geometry with a BSEffectShaderProperty, and BSStripParticleSystem geometry, in the forward epoch's sort, from
// snapshots taken at the engine's particle update (dclf-architecture.md, "Particles"). Core keeps the item class, its deferral in FrameValues'
// chunks, and the Effect port's particle eligibility.

#include "Features/DrawcallLimitFix/Features/Particles/ParticleSnapshots.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>
#include <string>

namespace DCLF::Features::Particles
{
	Api::Feature Feature();

	void RegisterReport(Api::InstallContext& a_context);

	void RegisterRows(Api::InstallContext& a_context);
	void RegisterStripRows(Api::InstallContext& a_context);
}
