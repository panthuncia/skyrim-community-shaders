// The test command "camfix.mount", for the horse camera: the first call places a horse at the player, the next has the player mount
// it, once the horse's 3D has loaded.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/Testing.h"

namespace Testing::Providers
{
	void RegisterCameraLatencyFix()
	{
		RegisterFeatureCommand("camfix", "mount", [](const std::string&, std::string& a_error) {
			auto* tasks = SKSE::GetTaskInterface();
			if (!tasks) {
				a_error = "no SKSE task interface";
				return false;
			}
			tasks->AddTask([] {
				static RE::ObjectRefHandle placed;
				auto* player = RE::PlayerCharacter::GetSingleton();
				auto* data = RE::TESDataHandler::GetSingleton();
				if (!player || !data)
					return;
				if (const auto horse = placed.get()) {
					const bool loaded = horse->Get3D() != nullptr;
					if (loaded)
						horse->ActivateRef(player, 0, nullptr, 1, false);
					logger::info("[CameraLatencyFix] test mount: {} {:08X}", loaded ? "activated" : "no 3D yet for", horse->GetFormID());
					return;
				}
				const RE::TESRace* horseRace = nullptr;
				for (const auto* race : data->GetFormArray<RE::TESRace>())
					if (race && race->formEditorID == "HorseRace")
						horseRace = race;
				RE::TESNPC* base = nullptr;
				for (auto* npc : data->GetFormArray<RE::TESNPC>())
					if (npc && horseRace && npc->race == horseRace && !npc->IsUnique()) {
						base = npc;
						break;
					}
				if (!base) {
					logger::warn("[CameraLatencyFix] test mount: no horse to place");
					return;
				}
				if (const auto horse = player->PlaceObjectAtMe(base, false)) {
					placed = horse->GetHandle();
					logger::info("[CameraLatencyFix] test mount: placed {:08X}", horse->GetFormID());
				}
			});
			return true;
		});
	}
}

#endif
