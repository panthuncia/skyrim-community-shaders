// Improved Camera, an SKSE plugin. In first person it hides the player's head, arms and back weapons right after the shadow maps,
// by shrinking those nodes, so shadows keep the whole body. DCLF samples rows once at the frame's start,
// so it names the player's third-person root as a late pose, and views drawn after the shadows leave the hidden parts out too.

#include "Features/DrawcallLimitFix/Integrations/ImprovedCamera/ImprovedCamera.h"
#include "Compat/Compat.h"
#include "Snapshot/EngineReads.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Integrations::ImprovedCamera
{
	namespace
	{
		bool PluginLoaded()
		{
			return Compat::IsLoaded(Compat::Mod::ImprovedCamera);
		}

		// Game thread. The player's third-person root while the camera is in first person.
		const void* Root()
		{
			if (!PluginLoaded())
				return nullptr;
			// Which body the player sees, not where the camera is: a player's state.
			const auto* camera = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCamera::GetSingleton());
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			if (!camera || !camera->IsInFirstPerson() || !player)
				return nullptr;
			return player->Get3D(false);
		}

		// Any thread. Whether the plugin is loaded, so the late pose is looked for.
		std::string Status()
		{
			return PluginLoaded() ? "plugin loaded, late pose on" : "plugin not loaded, late pose off";
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterLatePose({ .name = "improved camera first person", .root = &Root });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "improved camera", .install = &Install, .status = &Status };
	}
}
