// Improved Camera, an SKSE plugin, hides the player's head, arms and back weapons in first person by shrinking those nodes right after
// the shadow maps. DCLF samples its rows once, at the frame's start, so the third-person root is a late pose: the views drawn after the
// shadows leave the hidden parts out too.

#include "Compat/Compat.h"
#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "Snapshot/EngineReads.h"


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
			// Which body the player sees, not where the camera is: a player's state.
			const auto* camera = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCamera::GetSingleton());
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			if (!camera || !camera->IsInFirstPerson() || !player)
				return nullptr;
			return player->Get3D(false);
		}

		std::string Status()
		{
			return PluginLoaded() ? "plugin loaded, late pose on" : "plugin not loaded, late pose off";
		}

		void Install(Api::InstallContext& a_context)
		{
			// A registered late pose doubles the placement and palette buffers.
			if (PluginLoaded())
				a_context.RegisterLatePose({ .name = "improved camera first person", .root = &Root });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "improved camera", .install = &Install, .status = &Status };
	}
}
