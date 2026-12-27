// The test commands of Camera Latency Fix. "camfix.late-look" and "camfix.early-poll" (0|1) switch its developer options. "camfix.mount" is for
// the horse camera: the first call places a horse at the player, the next has the player mount it, once the horse's 3D has loaded.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/CameraLatencyFix.h"
#	include "Globals.h"
#	include "Testing/Testing.h"

namespace Testing::Providers
{
	void RegisterCameraLatencyFix()
	{
		const auto option = [](const char* a_name, CS::Setting<bool>& a_option) {
			RegisterFeatureCommand("camfix", a_name, [&a_option](const std::string& a_arg, std::string& a_error) {
				if (a_arg != "0" && a_arg != "1") {
					a_error = fmt::format("'{}' is not 0 or 1", a_arg);
					return false;
				}
				a_option = a_arg == "1";
				return true;
			});
		};
		option("late-look", globals::features::cameraLatencyFix.lateLook);
		option("early-poll", globals::features::cameraLatencyFix.earlyPoll);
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
