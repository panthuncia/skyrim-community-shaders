#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/HookSites.h"

namespace SceneRenderer::Scene
{
	namespace
	{
		/**
		 * @brief SE 24220 / AE 24724 (BipedAnim*, TESObjectREFR*, face node or null for the reference's own): shows or hides an actor's hair for
		 * the worn headgear. Every part's bit is reported after it, changed or not, for two mods. Hair Suppression Fix replaces the code
		 * around its two kHidden stores, so SWF's events for them never come. Dynamic Helmet Hair shows the hair again with a plain store,
		 * so the next call finds the bit clear and stores nothing, while the mirror still has the hair hidden.
		 */
		struct HairVisibility
		{
			static void thunk(void* a_biped, RE::TESObjectREFR* a_reference, RE::NiAVObject* a_face)
			{
				RE::NiPointer<RE::NiAVObject> face(a_face);
				if (!face && a_reference)
					face.reset(a_reference->GetFaceNodeSkinned());
				func(a_biped, a_reference, a_face);
				if (face)
					RE::BSVisit::TraverseScenegraphGeometries(face.get(), [](RE::BSGeometry* a_geometry) {
						PushHiddenUpdate(a_geometry);
						return RE::BSVisit::BSVisitControl::kContinue;
					});
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void InstallHairVisibility()
	{
		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) {
			logger::warn("[DCLF] hidden events: no SKSE task interface, so hair hidden by Hair Suppression Fix is not reported");
			return;
		}
		// Other plugins hook this prologue at kDataLoaded too, and some copy its first bytes into their own trampoline as they are (po3's FEC
		// copies 8). A rel32 jump copied that way leads nowhere, so CS's detour must come after theirs. SKSE runs this task once every
		// plugin has handled kDataLoaded, and Detours relocates a jump it finds there.
		tasks->AddTask([] {
			stl::detour_thunk<HairVisibility>(REL::RelocationID(24220, 24724));
			if (HairVisibility::func.address())
				HookSites::NoteDetour("hair visibility for worn headgear (Hair Suppression Fix)", HairVisibility::func.address());
		});
	}
}
