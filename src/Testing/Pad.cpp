// "pad": a simulated XInput gamepad. The XInput DLLs' functions are detoured, so the game, our input thread and other plugins all read it as
// they read a real one, and real gamepads are hidden. No driver, and nothing outside this process. Not in Release builds (Commands.cpp
// holds the stubs).
//
//   pad connect | disconnect          plugs it in or out. CS_TEST_PAD=1 has it connected once the game's data is loaded, 0 has it absent
//   pad press=<name>[+<name>][:<n>]   holds the buttons for n step frames (default 8): up down left right start back ls rs lb rb a b x y
//   pad left=<x>,<y>[:<n>]            a stick, -1 to 1, y up, for n step frames (default until the next one)
//   pad right=<x>,<y>[:<n>]
//   pad lt=<0..1>[:<n>] | rt=...      a trigger
//   pad mark                          remembers where the player is, where they and the camera look, and the event counts
//   pad check=<what>[;<what>]         fails the run unless each holds since the mark: moved=<units>, turned=<degrees>, still, events=<n>,
//                                     menu=<name>, no-menu=<name>, used, not-used
//   pad report                        the same values to the log
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Input/PollRecord.h"
#	include "RenderGraph/Mode.h"
#	include "Snapshot/EngineReads.h"
#	include "Utils/Switches.h"

#	include <Windows.h>

#	include <Xinput.h>
#	include <detours/detours.h>

#	include <atomic>
#	include <cmath>
#	include <utility>

namespace Testing
{
	namespace
	{
		using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
		using GetCapabilities = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);
		using SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

		struct Held
		{
			std::atomic<std::uint32_t> value{ 0 };  // buttons, or a stick's two halves, or a trigger
			std::uint32_t frames = 0;               // step frames left, 0: until the next one. The step clock's own
		};

		struct Pad
		{
			std::atomic<bool> connected{ false };
			std::atomic<std::uint32_t> packet{ 1 };
			Held buttons, left, right, leftTrigger, rightTrigger;
			bool installed = false;
		};

		Pad& ThePad()
		{
			static Pad pad;
			return pad;
		}

		std::uint32_t PackStick(float a_x, float a_y)
		{
			const auto half = [](float a_value) { return static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(std::clamp(a_value, -1.0f, 1.0f) * 32767.0f))); };
			return half(a_x) | (static_cast<std::uint32_t>(half(a_y)) << 16);
		}

		/** @brief One XInput DLL: its functions, and how often each was called. */
		struct Library
		{
			const wchar_t* file;
			GetState getState = nullptr, getStateEx = nullptr;
			GetCapabilities getCapabilities = nullptr;
			SetState setState = nullptr;
			std::atomic<std::uint64_t> states{ 0 }, capabilities{ 0 };
		};
		Library g_libraries[] = { { L"xinput1_3.dll" }, { L"xinput1_4.dll" }, { L"xinput9_1_0.dll" } };

		DWORD Fill(DWORD a_user, XINPUT_STATE* a_state)
		{
			auto& pad = ThePad();
			if (a_user != 0 || !pad.connected.load(std::memory_order_acquire))
				return ERROR_DEVICE_NOT_CONNECTED;
			if (!a_state)
				return ERROR_BAD_ARGUMENTS;
			*a_state = {};
			a_state->dwPacketNumber = pad.packet.load(std::memory_order_relaxed);
			auto& out = a_state->Gamepad;
			out.wButtons = static_cast<WORD>(pad.buttons.value.load(std::memory_order_relaxed));
			const auto stick = [](const Held& a_held, SHORT& a_x, SHORT& a_y) {
				const auto value = a_held.value.load(std::memory_order_relaxed);
				a_x = static_cast<SHORT>(value & 0xFFFF);
				a_y = static_cast<SHORT>(value >> 16);
			};
			stick(pad.left, out.sThumbLX, out.sThumbLY);
			stick(pad.right, out.sThumbRX, out.sThumbRY);
			out.bLeftTrigger = static_cast<BYTE>(pad.leftTrigger.value.load(std::memory_order_relaxed));
			out.bRightTrigger = static_cast<BYTE>(pad.rightTrigger.value.load(std::memory_order_relaxed));
			return ERROR_SUCCESS;
		}

		template <std::size_t N>
		struct Replacement
		{
			static DWORD WINAPI State(DWORD a_user, XINPUT_STATE* a_state)
			{
				++g_libraries[N].states;
				return Fill(a_user, a_state);
			}
			static DWORD WINAPI Capabilities(DWORD a_user, DWORD, XINPUT_CAPABILITIES* a_capabilities)
			{
				++g_libraries[N].capabilities;
				if (a_user != 0 || !ThePad().connected.load(std::memory_order_acquire))
					return ERROR_DEVICE_NOT_CONNECTED;
				if (!a_capabilities)
					return ERROR_BAD_ARGUMENTS;
				*a_capabilities = { .Type = XINPUT_DEVTYPE_GAMEPAD, .SubType = XINPUT_DEVSUBTYPE_GAMEPAD };
				a_capabilities->Gamepad = { 0xF3FF, 0xFF, 0xFF, -1, -1, -1, -1 };
				return ERROR_SUCCESS;
			}
			static DWORD WINAPI Vibrate(DWORD a_user, XINPUT_VIBRATION*)
			{
				return a_user == 0 && ThePad().connected.load(std::memory_order_acquire) ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
			}
		};

		template <std::size_t N>
		void Attach()
		{
			auto& library = g_libraries[N];
			const auto module = LoadLibraryW(library.file);
			if (!module)
				return;
			const auto attach = [&](auto& a_original, const char* a_name, auto a_replacement) {
				a_original = reinterpret_cast<std::remove_reference_t<decltype(a_original)>>(GetProcAddress(module, a_name));
				if (a_original && DetourAttach(reinterpret_cast<void**>(&a_original), reinterpret_cast<void*>(a_replacement)) != NO_ERROR)
					logger::error("[TEST] pad: a function of XInput library {} could not be replaced", N);
			};
			attach(library.getState, "XInputGetState", &Replacement<N>::State);
			// XInputGetStateEx, which has the guide button and no name. xinput9_1_0 has none.
			attach(library.getStateEx, MAKEINTRESOURCEA(100), &Replacement<N>::State);
			attach(library.getCapabilities, "XInputGetCapabilities", &Replacement<N>::Capabilities);
			attach(library.setState, "XInputSetState", &Replacement<N>::Vibrate);
		}

		void Install()
		{
			auto& pad = ThePad();
			if (std::exchange(pad.installed, true))
				return;
			DetourTransactionBegin();
			DetourUpdateThread(GetCurrentThread());
			Attach<0>();
			Attach<1>();
			Attach<2>();
			logger::info("[TEST] pad: the simulated gamepad stands in for XInput ({})", DetourTransactionCommit());
		}

		struct Mark
		{
			RE::NiPoint3 position;
			float yaw = 0.0f, cameraYaw = 0.0f;
			std::uint64_t made = 0, reached = 0;
		};
		Mark g_mark;

		std::uint64_t Sum(const Input::PollRecord::Events& a_events)
		{
			std::uint64_t sum = 0;
			for (const auto count : a_events)
				sum += count;
			return sum;
		}

		/** @brief Main thread. */
		Mark Now()
		{
			Mark now;
			if (const auto* player = CS_ENGINE_READ(Player, RE::PlayerCharacter::GetSingleton())) {
				now.position = player->GetPosition();
				now.yaw = player->GetAngleZ();
			}
			if (const auto* camera = CS_ENGINE_READ(Camera, RE::PlayerCamera::GetSingleton()); camera && camera->cameraRoot) {
				const auto& rotate = camera->cameraRoot->world.rotate;
				now.cameraYaw = std::atan2(rotate.entry[0][1], rotate.entry[1][1]);
			}
			const auto events = Input::PollRecord::Read().devices[static_cast<std::size_t>(Input::PollRecord::Device::Gamepad)];
			now.made = Sum(events.made);
			now.reached = Sum(events.reached);
			return now;
		}

		float Degrees(float a_from, float a_to)
		{
			return std::abs(std::remainder(a_to - a_from, 6.2831853f)) * 57.29578f;
		}

		struct Change
		{
			float moved = 0.0f, turned = 0.0f, cameraTurned = 0.0f;
			std::uint64_t made = 0, reached = 0;
		};

		Change SinceMark()
		{
			const auto now = Now();
			return { now.position.GetDistance(g_mark.position), Degrees(g_mark.yaw, now.yaw), Degrees(g_mark.cameraYaw, now.cameraYaw), now.made - g_mark.made, now.reached - g_mark.reached };
		}

		std::string Report()
		{
			const auto value = Input::PollRecord::Read();
			const auto change = SinceMark();
			std::string menus;
			if (auto* ui = CS_ENGINE_READ(UI, RE::UI::GetSingleton()))
				for (const auto& [name, entry] : ui->menuMap)
					if (entry.menu && ui->IsMenuOpen(name))
						menus += fmt::format("{}'{}'", menus.empty() ? "" : ", ", name.c_str());
			std::string calls;
			for (std::size_t i = 0; i < std::size(g_libraries); ++i)
				calls += fmt::format("{}{}/{}", i ? ", " : "", g_libraries[i].states.load(), g_libraries[i].capabilities.load());
			return fmt::format(
				"moved {:.0f}, turned {:.1f}, camera {:.1f} degrees, gamepad events made {} and reached {} since the mark; game's gamepad {} connected {} buttons {:04X} left "
				"({:.2f}, {:.2f}) right ({:.2f}, {:.2f}), enabled {}, used {}, polls {} ({} off the main thread, {} held); calls of state/capabilities in 1_3, 1_4, 9_1_0: {}; menus {}",
				change.moved, change.turned, change.cameraTurned, change.made, change.reached, static_cast<int>(value.pad.kind), value.pad.connected, value.pad.buttons, value.pad.leftX, value.pad.leftY,
				value.pad.rightX, value.pad.rightY, value.gamepadEnabled, value.gamepadUsed, value.polls, value.pollsOffMainThread, value.pollsHeld, calls, menus);
		}

		bool Check(std::string_view a_what, std::string& a_error)
		{
			const auto equals = a_what.find('=');
			const auto name = a_what.substr(0, equals);
			const auto argument = equals == std::string_view::npos ? std::string{} : std::string(a_what.substr(equals + 1));
			const auto change = SinceMark();
			const auto number = std::atof(argument.c_str());
			auto* ui = CS_ENGINE_READ(UI, RE::UI::GetSingleton());
			bool good = false;
			if (name == "moved")
				good = change.moved >= number;
			else if (name == "turned")
				good = std::max(change.turned, change.cameraTurned) >= number;
			else if (name == "still")
				good = change.moved < 5.0f && change.turned < 0.5f;
			else if (name == "events")
				good = change.reached >= static_cast<std::uint64_t>(number);
			else if (name == "menu")
				good = ui && ui->IsMenuOpen(argument);
			else if (name == "no-menu")
				good = ui && !ui->IsMenuOpen(argument);
			else if (name == "used" || name == "not-used")
				good = Input::PollRecord::Read().gamepadUsed == (name == "used");
			else
				return Refuse(a_error, "'{}' is no check of pad", name);
			return good || Refuse(a_error, "pad check '{}' failed: {}", a_what, Report());
		}

		bool Press(std::string_view a_names, std::uint32_t& a_buttons)
		{
			static constexpr std::pair<std::string_view, std::uint32_t> kButtons[] = { { "up", XINPUT_GAMEPAD_DPAD_UP }, { "down", XINPUT_GAMEPAD_DPAD_DOWN }, { "left", XINPUT_GAMEPAD_DPAD_LEFT },
				{ "right", XINPUT_GAMEPAD_DPAD_RIGHT }, { "start", XINPUT_GAMEPAD_START }, { "back", XINPUT_GAMEPAD_BACK }, { "ls", XINPUT_GAMEPAD_LEFT_THUMB }, { "rs", XINPUT_GAMEPAD_RIGHT_THUMB },
				{ "lb", XINPUT_GAMEPAD_LEFT_SHOULDER }, { "rb", XINPUT_GAMEPAD_RIGHT_SHOULDER }, { "a", XINPUT_GAMEPAD_A }, { "b", XINPUT_GAMEPAD_B }, { "x", XINPUT_GAMEPAD_X }, { "y", XINPUT_GAMEPAD_Y } };
			a_buttons = 0;
			for (;;) {
				const auto plus = a_names.find('+');
				const auto found = std::ranges::find(kButtons, a_names.substr(0, plus), &std::pair<std::string_view, std::uint32_t>::first);
				if (found == std::end(kButtons))
					return false;
				a_buttons |= found->second;
				if (plus == std::string_view::npos)
					return true;
				a_names.remove_prefix(plus + 1);
			}
		}

		/** @brief False when the game would crash as a gamepad connects: an outdated controlmap.txt leaves a context without controls. */
		bool Connect(std::string& a_error)
		{
			if (const auto missing = Input::PollRecord::Read().missingContexts)
				return Refuse(a_error, "the game's controlmap.txt lacks {} context(s), so it would crash with any gamepad; a mod or an old Skyrim - Patch.bsa has an outdated one", missing);
			ThePad().connected.store(true, std::memory_order_release);
			return true;
		}

		bool RunPad(const std::string& a_arg, std::string& a_error)
		{
			auto& pad = ThePad();
			if (a_arg == "mark") {
				g_mark = Now();
				return true;
			}
			if (a_arg == "report") {
				logger::info("[TEST] pad: {}", Report());
				return true;
			}
			std::string_view rest = a_arg;
			if (rest.starts_with("check=")) {
				rest.remove_prefix(6);
				for (;;) {
					const auto next = rest.find(';');
					if (!Check(rest.substr(0, next), a_error))
						return false;
					if (next == std::string_view::npos)
						break;
					rest.remove_prefix(next + 1);
				}
				logger::info("[TEST] pad: {} holds: {}", a_arg, Report());
				return true;
			}
			Install();
			++pad.packet;
			if (a_arg == "connect")
				return Connect(a_error);
			if (a_arg == "disconnect") {
				pad.connected.store(false, std::memory_order_release);
				return true;
			}
			const auto equals = rest.find('=');
			const auto colon = rest.find(':');
			if (equals == std::string_view::npos)
				return Refuse(a_error, "'{}' is no command of pad", a_arg);
			const auto name = rest.substr(0, equals);
			const auto value = std::string(rest.substr(equals + 1, colon == std::string_view::npos ? colon : colon - equals - 1));
			std::uint32_t frames = name == "press" ? 8 : 0;
			if (colon != std::string_view::npos && !ReadNumber(rest.substr(colon + 1), frames))
				return Refuse(a_error, "'{}' has no number of frames after its colon", a_arg);
			const auto hold = [&](Held& a_held, std::uint32_t a_value) {
				a_held.value.store(a_value, std::memory_order_relaxed);
				a_held.frames = frames;
			};
			if (name == "press") {
				std::uint32_t buttons = 0;
				if (!Press(value, buttons))
					return Refuse(a_error, "'{}' names a button the pad lacks", a_arg);
				hold(pad.buttons, buttons);
			} else if (name == "left" || name == "right") {
				float x = 0.0f, y = 0.0f;
				if (std::sscanf(value.c_str(), "%f,%f", &x, &y) != 2)
					return Refuse(a_error, "'{}' is not {}=<x>,<y>", a_arg, name);
				hold(name == "left" ? pad.left : pad.right, PackStick(x, y));
			} else if (name == "lt" || name == "rt") {
				hold(name == "lt" ? pad.leftTrigger : pad.rightTrigger, static_cast<std::uint32_t>(std::clamp(std::atof(value.c_str()), 0.0, 1.0) * 255.0));
			} else {
				return Refuse(a_error, "'{}' is no command of pad", a_arg);
			}
			logger::info("[TEST] pad: {}", a_arg);
			return true;
		}
	}

	void RegisterPadCommand()
	{
		RegisterCommand("pad", RunPad);
		if (!Switches::IsSet("CS_TEST_PAD"))
			return;
		Install();
		std::string error;
		if (Switches::On("CS_TEST_PAD") && !Connect(error))
			logger::error("[TEST] pad: {}", error);
	}

	void TickPad()
	{
		auto& pad = ThePad();
		for (auto* held : { &pad.buttons, &pad.left, &pad.right, &pad.leftTrigger, &pad.rightTrigger })
			if (held->frames && --held->frames == 0) {
				held->value.store(0, std::memory_order_relaxed);
				++pad.packet;
			}
	}
}

#endif
