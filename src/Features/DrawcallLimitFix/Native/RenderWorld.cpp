#include "Features/DrawcallLimitFix/Native/RenderWorld.h"

#include "Deferred.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/Skeleton/Skeleton.h"
#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/Features/Precipitation/Precipitation.h"
#include "Features/DrawcallLimitFix/Features/Sky/Sky.h"
#include "Features/DrawcallLimitFix/Features/Water/Draw/WaterDraw.h"
#include "Features/DrawcallLimitFix/Features/Water/Water.h"
#include "Features/ViewAtmosphere.h"
#include "RenderGraph/Native/EngineAccess.h"
#include "RenderGraph/Native/RenderScene.h"
#include "RenderGraph/Native/WorldPass.h"
#include "Snapshot/Publication.h"
#include "Utils/Logging.h"

#include "Globals.h"
#include "State.h"

#include <cstdint>

namespace RenderGraph::Engine::Native
{
	namespace
	{
		using Access::Global;

		/** @brief The pre-resolve (SE 99938, AE 106583) for the main accumulator with render flags a_flags. */
		void PreResolve(std::uint32_t a_flags)
		{
			{
				const WorldPass::ShiftWindow window;
				globals::deferred->WorldStart();
			}
			DCLF::Features::Sky::MainBatch();  // outside a depth shift window
			const WorldPass::ShiftWindow window;
			globals::deferred->WorldOpaqueEnd();
			// The water mask block (SE +0x3C5, AE +0x3B4). The water blend tests that TAA's form is 1: without the reset, a frame without water
			// would clear and blend the water histories for nothing.
			const bool mask = DCLF::Features::Water::Indirect::MaskBatchWanted();
			WorldPass::SetTaaForm(mask ? 1 : 0);
			if (mask) {
				Access::MustTake(Skeleton::ClearDepth(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN, D3D11_CLEAR_STENCIL), "the water mask's stencil clear");
				DCLF::Features::Water::NativeMaskBatch();
			}
			if (a_flags & 0x40)
				ImageSpace::NativeReflections();
		}

		/** @brief The post-resolve (SE 99939, AE 106584) for the main accumulator with render flags a_flags. */
		void PostResolve(RE::BSShaderAccumulator* a_accumulator, std::uint32_t a_flags, bool a_firstPerson)
		{
			const WorldPass::ShiftWindow window;
			// Under water, the blended draw comes before the water.
			const bool underwater = WorldPass::Underwater() == 2;
			// The blended draw ends with the engine's grouped alphas, whose rain and snow CS draws from the frame ticket.
			if (underwater) {
				DCLF::Features::Forward::NativeBlendedDraw();
				DCLF::Features::Precipitation::NativePrecipitation();
			}
			// SetRenderTarget(0, kMAIN, SRTM_FORCE_COPY_RESTORE) with kMAIN bound copies it into its copy.
			Access::MustTake(Skeleton::CopyMain(), "the post-resolve's copy of kMAIN");
			const bool blend = WorldPass::WaterBlendRuns(a_flags);
			WorldPass::SetRawWater(blend);
			DCLF::Features::Water::NativeSurfaceBatch(a_accumulator);
			if (blend)
				ImageSpace::NativeWaterBlend();
			globals::features::viewAtmosphere.CompositeAfterWater();
			// The engine's state flush clears kMAIN_ONLY_ALPHA and the TAA mask here when ImageSpaceManager +0x168's effect
			// (ApplyReflections) is active. CS keeps that effect off on the game side (Snapshot/SideEffects), so the mask is cleared with
			// kMAIN before the world instead (Native/RenderScene, ClearWorldTargets).
			if (!underwater) {
				DCLF::Features::Forward::NativeBlendedDraw();
				DCLF::Features::Precipitation::NativePrecipitation();
			}
			// RenderBatches(0x5C006072). First person draws the glare in RenderFirstPersonView instead.
			if (!a_firstPerson) {
				const WorldPass::Scope glare(WorldPass::Point::SunGlare);
				DCLF::Features::Sky::SubmitGlare();
			}
		}
	}

	void RenderWorld(bool a_firstPerson)
	{
		ZoneScopedN("CS.Native.RenderWorld");
		globals::state->BeginPerfEvent("World");
		const WorldPass::RenderWorldScope worldPass;
		auto* const accumulator = Global<RE::BSShaderAccumulator*>(528064, 415009);
		// Not written: the render mode (411475, 7 for the world), read only by the engine's RenderSSAO and effect shader setup, which
		// do not run, and the reflections' camera (415299), which Main::RenderScene already set to this camera.
		// Sun::UpdateOcclusionQueries is not called: the game side takes the sun query's answer in its capture (Sky's SunQuery.cpp).
		PreResolve((a_firstPerson ? 0x10u : 0u) | 0x41u);
		ImageSpace::RenderWorldImageSpace();
		PostResolve(accumulator, (Scene::Current().postResolveFlag ? 1u : 0u) | 0x40u, Scene::Current().firstPerson);
		// The shadow state the resolve functions leave is not written, since no engine code after reads it (the post chain sets every target).
		// ClearItemsList and RenderFirstPersonView_End are not called: nothing registers into the main accumulator, so its lists are empty.
		// Sun::SubmitOcclusionQuery(1, ...), tagged with the snapshot it is drawn for.
		if (const auto& snapshot = Snapshot::Current()) {
			if (const auto* block = snapshot->Block<DCLF::Features::Sky::SunQueryBlock>())
				DCLF::Features::Sky::SubmitSunQuery(*block, snapshot->id);
		}
		// Main::RenderWorld's clears of 414748 and 414749 are not made, since nothing reads those.
		globals::state->EndPerfEvent();
	}
}
