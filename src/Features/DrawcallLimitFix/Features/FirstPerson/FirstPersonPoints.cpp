// The first-person view's points, which the frame driver calls, and the hook on Main::ClearMasks, which it makes as well.

#include "Features/DrawcallLimitFix/Features/FirstPerson/FirstPersonView.h"
#include "Snapshot/EngineReads.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/EngineAccess/RenderThreadBudget.h"
#include "SceneRenderer/Extensions/Triggers.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Utils/NativeHooks.h"
#include "Utils/VersionedRelocation.h"

namespace DCLF::Features::FirstPerson
{
	namespace
	{
		Api::TriggerId colourRender;

		/** @brief Main::RenderPlayerView's call of Main::ClearMasks (SE 100410, AE 107128), in first person only. */
		std::uintptr_t ClearMasksSite() { return REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x8BE, 0x8CE, 0x8EB); }

		/**
		 * @brief It registers the first-person list cull's entries into an accumulator that nothing draws from, and unhides the first-person root,
		 * which the driver does just before. So nothing of it is needed.
		 */
		struct ClearMasks
		{
			static void thunk() { NativeHooks::Fired<ClearMasks>(); }
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void ColourDrawPoint()
	{
		RenderThreadBudget::Hook budget(RenderThreadBudget::Site::AfterOpaque);
		Extensions::TriggerScope trigger(colourRender);
		ExecuteColour();
	}

	void CullPoint()
	{
		// As the first-person cull saw them, for the next frame's member chains.
		if (Extensions::ViewRegistered(gView))
			if (auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton()))
				FrameGlobals::NoteFirstPersonCulled(player->Get3D(true));
	}

	void DepthDrawPoint(bool a_controlDriven)
	{
		RenderThreadBudget::Hook budget(RenderThreadBudget::Site::ZPrepass);
		TakeDepthRange(a_controlDriven);
	}

	void PreflightHooks()
	{
		HookSites::RequireSkippingCall("Main::RenderPlayerView's call of Main::ClearMasks", ClearMasksSite(), "while CS draws the game");
	}

	void InstallHooks(Api::InstallContext& a_context)
	{
		colourRender = a_context.FindTrigger("fp.colour-render");
		stl::write_thunk_call<ClearMasks>(ClearMasksSite());
		NativeHooks::Reached<ClearMasks>("first person");
	}
}
