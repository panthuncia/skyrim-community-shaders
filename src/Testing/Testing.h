#pragma once

// The in-game test runner (docs/development/testing.md). It reads CommunityShaders-Test.json, tracks the load milestones, runs the
// configured steps and writes CommunityShaders-Test.status.json. It does not depend on any feature. Features add commands, waits
// and load holds through the functions below.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

struct IDXGIFactory;

namespace Testing
{
	/**
	 * @brief SKSEPlugin_Load, after Switches::ApplyEnvironmentFile and before anything reads a switch: reads the test configuration
	 * and applies its switches. Release builds (CS_RELEASE_PROFILE) read none: no test runs there, and the commands, waits and steps
	 * do nothing.
	 */
	void LoadConfig();

	/** @brief SKSEPlugin_Load, after Util::LogTee::Install: the log watcher for the expectations and the last error line. */
	void InstallLogWatcher();

	/**
	 * @brief SKSEPlugin_Load, with the engine hooks, in a test run only: the commands' engine hooks (PlayerCharacter::Update, where the
	 * "fly" command steps) and the reader of the scene's cuts that "direct-update" compares with. Not on VR.
	 */
	void InstallCommandHooks();

	/** @brief SKSE's message handler: the lifecycle's SKSE milestones (kDataLoaded, kPreLoadGame, kNewGame, kPostLoadGame). */
	void OnSkseMessage(std::uint32_t a_type);

	/**
	 * @brief Render side, after every Present (the render frame end, beside State::Reset): the render frame count, the live-image
	 * shots and the exit. Reads no game state.
	 */
	void OnFrameEnd();

	/**
	 * @brief Game side, after every Present's render frame end, on the thread that presented: milestones, the steps and their
	 * commands, the status file. A Present outside a game update (the main menu, a loading screen's thread) is a game frame of its
	 * own and runs the steps. A routed update (native) calls it at its publish instead, and its render's Present does not.
	 */
	void OnGamePresent();

	/**
	 * @brief Game thread, once per game update, when its snapshot is published (Main::Update's call of Main::DrawFrame): the step
	 * clock moves one game frame. The steps and the commands spread over frames run at the update's first Present, inside its
	 * render half, as they always did. Their game work (a console command, a coc among them) is queued and runs on the main thread
	 * after the update's frame jobs, where the engine is on one thread and a coc shows its loading screen.
	 * Steps count game frames, so a cadence run takes its steps at the same game time as a normal one; with dropped renders a step
	 * runs at the first rendered update at or after its frame.
	 */
	void OnGameUpdate();

	/** @brief Mouse counts of the "look" command, x right and y down. */
	struct LookCounts
	{
		std::int32_t x = 0, y = 0;
	};

	/** @brief The input poll's event dispatch (Hooks.cpp), serving thread: the "look" command's mouse counts for this poll. */
	LookCounts TakeLookCounts();

	/**
	* @brief The same, after the dispatch: a_counts join the player's look vector as the mouse would set it, which the next player update
	* reads. With Camera Latency Fix's input tap they are consumed through it, so late look sees them as the game does.
	*/
	void ApplyLook(LookCounts a_counts);

	/**
	* @brief The input poll's events with the "stick" command's right stick in front while it is held off centre, as the gamepad's poll
	* queues it. a_head holds the new list's head. Main thread, before the dispatch.
	*/
	RE::InputEvent* const* WithStick(RE::InputEvent* const* a_events, RE::InputEvent*& a_head);

	/** @brief The input dispatch's signature (Hooks.cpp's poll thunk passes the engine's own). */
	using InputDispatch = void (*)(RE::BSTEventSource<RE::InputEvent*>*, RE::InputEvent* const*);

	/**
	* @brief The same, after the dispatch: the keys "dikey <code>,mapped" holds, sent through a_dispatch as the keyboard sends a held key
	* every poll. Main thread.
	*/
	void DispatchHeldKeys(InputDispatch a_dispatch, RE::BSTEventSource<RE::InputEvent*>* a_dispatcher);

	/** @brief One input poll's test input (Hooks.cpp's poll thunk), made where the devices were read: the counts are taken even when the menu eats the poll. */
	struct PollInput
	{
		LookCounts look = TakeLookCounts();
		RE::InputEvent* stick = nullptr;

		/** @brief Before the dispatch: the events to dispatch. */
		RE::InputEvent* const* WithStick(RE::InputEvent* const* a_events) { return Testing::WithStick(a_events, stick); }

		/** @brief After the dispatch, whose engine function is at a_dispatch: the look counts and the held keys. */
		void AfterDispatch(std::uintptr_t a_dispatch, RE::BSTEventSource<RE::InputEvent*>* a_dispatcher)
		{
			ApplyLook(look);
			DispatchHeldKeys(reinterpret_cast<InputDispatch>(a_dispatch), a_dispatcher);
		}
	};

	/** @brief PlayerCharacter::Update's start (the stall probe's look hops): the "look angle:<counts>" step, straight into the player's yaw before the update reads it. */
	void StepLookAngle(RE::PlayerCharacter* a_player);

	/** @brief Publication's game-update pacing: CS_TEST_UPDATE_JITTER's wait at the scope's end, after the cap's wait, so the cap's slots do not absorb it. */
	struct UpdateJitter
	{
		~UpdateJitter();
	};

	/**
	 * @brief CS_TEST_ADAPTER=<part of its name>: the game makes its device on that GPU. A PC with two can then test both: the game
	 * itself takes the first one whatever its INI says. At the game's CreateDXGIFactory, before it reads the adapter.
	 */
	void TakeAdapter(IDXGIFactory* a_factory);

	/** @brief CS_TEST_UNFOCUSED=1: the run is the tabbed-out window, whatever has the foreground. True, with a_unfocused set, when it is on. */
	bool HoldUnfocused(std::atomic<bool>& a_unfocused);

	/**
	 * @brief CS_TEST_PIN_COMPOSITE_SIZE=1: a defect a capture's size check must find. The deferred composite's groups become the smallest
	 * it ever had, for good.
	 */
	void PinCompositeSize(std::uint32_t& a_groupsX, std::uint32_t& a_groupsY);

	/** @brief Whether a test configuration was read: this run is a test run. */
	bool Configured();

	/** @brief The run folder the configuration names; empty outside a test run. */
	std::filesystem::path RunDirectory();

	namespace Holds
	{
		/**
		 * @brief Any thread: a load hold starts (a_active) or ends. While any hold is active the world is not ready.
		 * DCLF's load hold reports here as "dclf:load-hold".
		 */
		void Set(std::string_view a_name, bool a_active);

		/** @brief Any thread: DCLF's load hold starts or ends. An end also ends its world part, "dclf:load-hold-world". */
		void SetLoad(bool a_active);

		/** @brief Any thread: whether any hold is active. */
		bool Any();

		/** @brief Any thread: the active holds' names. */
		std::vector<std::string> List();
	}

	/**
	 * @brief A command's body. It runs on the render thread at Present. a_arg is the step's arg. It returns false with a_error set
	 * when it could not run, which fails the step.
	 */
	using Command = std::function<bool(const std::string& a_arg, std::string& a_error)>;

	/** @brief A command's refusal: a_error gets the formatted text. Returns false. */
	template <class... Args>
	bool Refuse(std::string& a_error, fmt::format_string<Args...> a_format, Args&&... a_args)
	{
		a_error = fmt::format(a_format, std::forward<Args>(a_args)...);
		return false;
	}

	/** @brief Any time before the steps run: a command by name. A later registration of the same name replaces it. */
	void RegisterCommand(std::string a_name, Command a_command);

	/**
	 * @brief Every command whose name starts with a_prefix that has no exact registration ("dclf:" for DCLF's). The command gets the
	 * whole name in a_name. It returns false with a_error set when it does not know the name.
	 */
	void RegisterCommandPrefix(std::string a_prefix, std::function<bool(const std::string& a_name, const std::string& a_arg, std::string& a_error)> a_command);

	/** @brief Whether a command of this name is registered, by name or by prefix. */
	bool HasCommand(std::string_view a_name);

	/**
	 * @brief Any time before the steps run: a feature's named test command, which a "call" step runs as
	 * "<owner>.<name>[=<arg>]". The render graph's commands are owner "org". A later registration of the same name replaces it.
	 */
	void RegisterFeatureCommand(std::string a_owner, std::string a_name, Command a_command);

	/** @brief Render thread: runs the feature command a_owner.a_name with a_arg. False with a_error set when none is registered. */
	bool RunFeatureCommand(std::string_view a_owner, std::string_view a_name, const std::string& a_arg, std::string& a_error);

	/**
	 * @brief Any thread: a_value under a_key in the status file's "report" object. The harness reads it after the run
	 * ("graph_frames" for expect.graph_frames). Latest wins. Does nothing outside a test run.
	 */
	void SetReport(std::string a_key, nlohmann::json a_value);

	/** @brief A wait condition by name (a step's wait). Render thread at Present. True once the condition holds. */
	void RegisterWait(std::string a_name, std::function<bool()> a_holds);

	/** @brief Something to run when the exit step ends the process, before the logs are flushed (a feature's final report). */
	void RegisterExitReport(std::function<void()> a_report);

	/**
	 * @brief Render thread: runs one command line. "<command>[=<arg>]" runs a registered command by its cs-test step name
	 * ("shot=a", "dclf:cull=off", "org:rebuild"), and any other line runs as a console command. Returns false with a_error set
	 * when the command fails.
	 */
	bool RunCommandLine(const std::string& a_line, std::string& a_error);

	/** @brief Any thread: a command line to run at the next Present (DevBench's communityshaders.dclf). */
	void QueueCommandLine(std::string a_line);

	/**
	 * @brief Any thread: the GPU device was lost. Writes the outcome device-lost with the fault, then ends the process two
	 * seconds later in a test run. a_where names the path that saw it.
	 */
	void ReportDeviceLost(std::string_view a_where, std::uint64_t a_faultAddress, std::string_view a_faultKind, std::string_view a_markers);

	/** @brief The presenting thread, after Present: a removed, reset or hung device ends the test run with the outcome device-lost. */
	void NotePresentResult(long a_result);

	/** @brief Any thread, at an engine write outside GameThread::Write (a_what) from a_where: fatal in a test run. */
	void ReportUnsafeWrite(std::string_view a_where, std::string_view a_what);

	/** @brief The unhandled exception filter: writes the outcome crashed. Best effort; it does not allocate much. */
	void ReportCrash(std::uint32_t a_code, const void* a_address);

	/** @brief The hang watchdog's thread, after its report: writes the outcome hang and ends the process in a test run. */
	void ReportHang(double a_seconds);

	/**
	 * @brief Any thread, at a fatal error: in a test run, writes the outcome failed with a_reason and ends the process, so no message
	 * box holds the game until the hang watchdog fires. Returns outside a test run, or when the run already has its outcome.
	 */
	void ReportFatal(std::string_view a_reason);
}
