// Particle shader geometry: the object class and the root its geometry hangs under.
//
// Every TESEffectShader's particle shader geometry hangs under one NiNode (TESEffectShader AE 17325 attaches it there), which the
// shared particles job updates (AE 17341). Its pointer is a global (AE 400800, SE 514640). The job detaches a dead geometry
// through the root's DetachChildAt (vtable +0x1D0), so the scene tracker sees it.

#include "Features/DrawcallLimitFix/Features/ParticleShader/ParticleShader.h"
#include "Features/DrawcallLimitFix/Features/ParticleShader/ParticleShaderSnapshots.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "Snapshot/EngineReads.h"

#include <string>

namespace DCLF::Features::ParticleShader
{
	namespace
	{
		constexpr Engine::Offset kParticleShaderRoot{ { 400800 }, { 514640 } };

		/** @brief Game thread, every update and at each category capture. One read. */
		RE::NiNode* EffectParticleRoot()
		{
			return CS_ENGINE_READ(Scene, CapturePoint, Engine::Global<RE::NiNode*>(kParticleShaderRoot));
		}

		void Lines(std::string& a_text)
		{
			const auto s = Snapshots::Get().TakeCounters();
			a_text += fmt::format(
				"[DCLF] particle shader snapshots: {} thunk calls, {} captures ({} contended), {} followed, peak {} quads; {} taken, {} without a "
				"snapshot, {} too big for their block, {} block growths asked, {} property recaptures, {} leaf recaptures; {} tables published, {} records pruned\n",
				s.thunks, s.captures, s.contended, s.followed, s.peakQuads, s.taken, s.withoutSnapshot, s.unfit, s.grown, s.recaptured, s.leafRecaptured, s.published, s.pruned);
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::ParticleShader, .categoryRoot = &EffectParticleRoot });
			RegisterPort(a_context);
			RegisterPrograms(a_context);
			Snapshots::Get().Install(a_context);
			RegisterRows(a_context);
			a_context.RegisterReportLines({ .name = "particle shader", .point = Api::ReportPoint::AsyncWork, .text = &Lines });
			logger::info("[DCLF] particle shader: on: the shader effects' particle root is tracked");
		}
	}

	Api::Feature Feature()
	{
		return { .name = "particle-shader", .install = &Install };
	}
}
