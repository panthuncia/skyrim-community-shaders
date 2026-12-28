#include "Features/CameraLatencyFix.h"

#include "Features/CameraLatencyFix/InputTap.h"
#include "Features/CameraLatencyFix/LateLook.h"
#include "Features/CameraLatencyFix/UpdateChain.h"
#include "I18n/I18n.h"
#include "Input/InputThread.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

#include <imgui.h>

#define I18N_KEY_PREFIX "feature.camera_latency_fix."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CameraLatencyFix::Settings,
	UnlockThirdPersonYaw,
	RawInput)

CameraLatencyFix::CameraLatencyFix()
{
	earlyPoll.Bind(CS::SettingRegistry::Declare("CameraLatencyFix.EarlyPoll"));
	lateLook.Bind(CS::SettingRegistry::Declare("CameraLatencyFix.LateLook"));
	settings.UnlockThirdPersonYaw.Bind(CS::SettingRegistry::Declare("CameraLatencyFix.UnlockThirdPersonYaw"));
	settings.RawInput.Bind(CS::SettingRegistry::Declare("CameraLatencyFix.RawInput"));
}

Feature::BootToggleLock CameraLatencyFix::GetBootToggleLock() const
{
	return { T(TKEY("always_on"), "Always on"),
		T(TKEY("always_on_tooltip"),
			"Without it the view turns only as often as the game updates, which looks like stutter at higher frame rates.") };
}

void CameraLatencyFix::DrawDeveloperOptions()
{
	Util::Checkbox(T(TKEY("early_poll"), "Early Input Poll"), earlyPoll);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("early_poll_tooltip"),
							  "Reads mouse, keyboard and gamepad at the start of each game update instead of near its end, so the update that follows "
							  "a move already uses it. Saves one game update of look and control latency. Always on while Late Look is on."));
	}

	Util::Checkbox(T(TKEY("late_look"), "Late Look"), lateLook);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("late_look_tooltip"),
							  "Community Shaders turns the camera by your mouse and gamepad itself, with the game's sensitivity "
							  "settings, and each rendered frame turns the view by the input read since the last game update, so the view follows the "
							  "mouse at the render rate. Camera mods that change how look input turns the camera have no effect while this is on. "
							  "Not saved: it is on again the next time the game starts."));
	}
}

void CameraLatencyFix::DrawSettings()
{
	if (!CameraLatency::InputTap::Installed())
		Util::Text::WrappedWarning("%s", T(TKEY("not_installed"),
											 "Another mod changed the game's input code, so this fix is not running and the settings below do nothing. "
											 "CommunityShaders.log has the details."));
	{
		const bool tdm = CameraLatency::LateLook::TrueDirectionalMovementLoaded();
		auto _ = Util::DisableGuard(!lateLook || tdm);
		bool unlock = settings.UnlockThirdPersonYaw || tdm;
		if (ImGui::Checkbox(T(TKEY("unlock_third_person_yaw"), "Free Third-Person Camera"), &unlock) && !tdm)
			settings.UnlockThirdPersonYaw = unlock;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("unlock_third_person_yaw_tooltip"),
							  "In third person: turning the mouse turns the camera around the character instead of turning the "
							  "character, as the game does while you stand with your weapon sheathed. The character then keeps facing its way when it "
							  "moves or draws a weapon, unless a mod turns it. Always on while True Directional Movement is installed, which turns "
							  "the character toward where it moves."));
	}
	Util::Checkbox(T(TKEY("raw_input"), "Read the Mouse With Raw Input"), settings.RawInput);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("raw_input_tooltip"),
							  "Community Shaders reads the mouse and gamepad on its own thread. On: the mouse comes from Windows "
							  "Raw Input, every report as it arrives, and the cursor is kept inside the game window while you play. Off: the same thread "
							  "reads the game's DirectInput mouse 1000 times a second instead. Turn it off if another mod that reads the mouse stops "
							  "working. The thread also switches to DirectInput by itself when another program keeps taking Raw Input."));
	}
}

void CameraLatencyFix::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;
	const auto chain = CameraLatency::UpdateChain::GetStats();
	ImGui::Text(T(TKEY("debug_early_poll"), "Early polls: %llu, Poll controls jobs skipped: %llu, polled: %llu"), chain.earlyPolls, chain.jobSkips, chain.jobPolls);
	const auto input = Input::Thread::GetStats();
	const char* source = T(TKEY("debug_input_source_none"), "not running");
	if (input.source == Input::Thread::Source::RawInput)
		source = T(TKEY("debug_input_source_raw"), "Raw Input");
	else if (input.source == Input::Thread::Source::DirectInput && input.bySetting)
		source = T(TKEY("debug_input_source_dinput_setting"), "DirectInput (setting)");
	else if (input.source == Input::Thread::Source::DirectInput)
		source = T(TKEY("debug_input_source_dinput"), "DirectInput (fallback)");
	ImGui::Text(T(TKEY("debug_input_source"), "Mouse source: %s"), source);
	ImGui::Text(T(TKEY("debug_input_thread"), "Raw Input reports: %llu, registration lost: %llu, DirectInput reads: %llu"), input.reports, input.registrationLost,
		input.fallbackReads);
	ImGui::Text(T(TKEY("debug_input_pad"), "Gamepad: %s, polls: %llu"),
		input.padConnected ? T(TKEY("debug_input_pad_connected"), "connected") : T(TKEY("debug_input_pad_none"), "none"), input.padPolls);
	ImGui::Text(T(TKEY("debug_input_clip"), "Cursor confined: %s (confined %llu times, released %llu)"),
		input.clipped ? T(TKEY("debug_input_clip_yes"), "yes") : T(TKEY("debug_input_clip_no"), "no"), input.clips, input.clipReleases);
	const auto tap = CameraLatency::InputTap::GetStats();
	ImGui::Text(T(TKEY("debug_tap"), "Mouse reads: game %llu, render %llu; polls with a gamepad gain: %llu"), tap.gameReads, tap.renderReads, tap.padPolls);
	const auto look = CameraLatency::LateLook::GetStats();
	ImGui::Text(T(TKEY("debug_applied"), "Game updates turned by Community Shaders: %llu, left to the game: %llu"), look.applied, look.leftToGame);
	ImGui::Text(T(TKEY("debug_corrected"), "Renders: %llu, corrected: %llu, reset at cuts: %llu"), look.renders, look.corrected, look.historyResets);
	ImGui::Text(T(TKEY("debug_correction"), "Correction: mean %.2f deg, max %.2f deg"), look.meanCorrectionDeg, look.maxCorrectionDeg);
	ImGui::Text(T(TKEY("debug_lag"), "Game camera behind: mean %.2f deg, max %.2f deg"), look.meanLagDeg, look.maxLagDeg);
	using Lock = CameraLatency::LateLook::LookLock;
	ImGui::Text(T(TKEY("debug_locked"), "Not corrected: off %llu, not world %llu, menu %llu, camera %llu, input %llu"), look.LockedBy(Lock::Off),
		look.LockedBy(Lock::NotWorld), look.LockedBy(Lock::Menu), look.LockedBy(Lock::Camera), look.LockedBy(Lock::Input));
	ImGui::Text(T(TKEY("debug_yaw_unlocked"), "Third-person yaw unlocked: %s (True Directional Movement: %s)"),
		CameraLatency::LateLook::YawUnlocked() ? T(TKEY("debug_yes"), "yes") : T(TKEY("debug_no"), "no"),
		CameraLatency::LateLook::TrueDirectionalMovementLoaded() ? T(TKEY("debug_tdm_loaded"), "loaded") : T(TKEY("debug_tdm_not_loaded"), "not loaded"));
}

void CameraLatencyFix::PostPostLoad()
{
	// Each part needs the other: late look applies the tap's counts at the early poll. So both are checked first, and neither goes in
	// when another plugin holds one of the sites.
	const bool poll = CameraLatency::UpdateChain::SiteIsEngines();
	const bool tap = CameraLatency::InputTap::SiteIsEngines();
	if (poll && tap) {
		CameraLatency::UpdateChain::Install();
		CameraLatency::InputTap::Install();
	} else {
		logger::warn("[CameraLatencyFix] the early poll and late look are not installed: the game reads its input itself");
	}
	CameraLatency::LateLook::Install();
}

void CameraLatencyFix::SaveSettings(json& o_json)
{
	o_json = settings;
}

void CameraLatencyFix::LoadSettings(json& o_json)
{
	settings = o_json;
}

void CameraLatencyFix::RestoreDefaultSettings()
{
	settings = {};
}
