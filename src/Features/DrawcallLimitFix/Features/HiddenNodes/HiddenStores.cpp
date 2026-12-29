// The stores become mirror updates on the storing thread, when the bit changes.

#include "Features/DrawcallLimitFix/Features/HiddenNodes/HiddenNodes.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/Capture/HiddenSweep.h"
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/Extensions/Registry.h"

namespace DCLF::Features::HiddenNodes
{
	namespace
	{
		// Set before any event arrives.
		const Api::ShowVeto* showVeto = nullptr;
		// The site id for plugins' writes through SWF. It comes right after SWF's own stores.
		std::uint32_t writeSite = 0;
		// InstallStores ran, so the hair detour goes in once the data has loaded.
		bool storesInstalled = false;

		void OnHidden(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			const auto& event = *reinterpret_cast<const SWF_HiddenEvent*>(a_event);
			Scene::PushHiddenUpdate(event.object, event.site);
		}

		void OnSceneWrite(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			const auto& write = *reinterpret_cast<const SWF_SceneWriteEvent*>(a_event);
			if (write.kind == SWF_WRITE_HIDDEN)
				Scene::PushHiddenUpdate(write.object, writeSite);
		}

		// A plugin's report of a hidden store it made itself. Write fires nothing for a bit the object already holds.
		void OnWritten(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			const auto& written = *reinterpret_cast<const SWF_WrittenEvent*>(a_event);
			if ((written.fields & SWF_FIELD_HIDDEN) && written.object)
				Scene::PushHiddenUpdate(written.object, writeSite);
		}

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
						Scene::PushHiddenUpdate(a_geometry, writeSite);
						return RE::BSVisit::BSVisitControl::kContinue;
					});
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// A vetoed store does not run and sends no event. The open word keeps the common case to a single load.
		std::int32_t VetoShow(const SWF_EventHeader* a_event, void*)
		{
			const auto& event = *reinterpret_cast<const SWF_ShowFilterEvent*>(a_event);
			return showVeto->open->load(std::memory_order_relaxed) != 0 && showVeto->vetoes(event.object) ? 1 : 0;
		}

		/** @brief Subscribes to SWF's hidden stores and registers the show filter. Main thread, at PostPostLoad. */
		void InstallStores()
		{
			showVeto = &Extensions::RegisteredShowVeto();
			writeSite = SceneWriter::Api()->SiteCount(SWF_EVENT_HIDDEN);
			// One site more, for what the sweep finds.
			Extensions::NoteHiddenSourceSites(writeSite + 2);
			HiddenSweep::Install(writeSite + 1);
			SceneWriter::AddFilter(SWF_FILTER_SHOW, &VetoShow);
			SceneWriter::Follow(SWF_EVENT_HIDDEN, &OnHidden);
			SceneWriter::Follow(SWF_EVENT_SCENE_WRITE, &OnSceneWrite);
			SceneWriter::Follow(SWF_EVENT_WRITTEN, &OnWritten);
			storesInstalled = true;
			logger::info("[DCLF] hidden events: {} SceneWriterFramework stores", writeSite);
		}
	}

	Api::Feature Feature()
	{
		// Early hooks, because the LOD gates follow the hidden events.
		return { "hidden-nodes", [](Api::InstallContext&) {}, &InstallStores };
	}

	void InstallHairVisibility()
	{
		if (!storesInstalled)
			return;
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
