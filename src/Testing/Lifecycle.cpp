// The load milestones and phases, and the phase timeouts.
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Mode.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/RenderThread.h"
#include "Snapshot/EngineReads.h"
#include "Testing/Internal.h"
#include "Testing/Providers/Providers.h"

#include "Features/DrawcallLimitFix.h"
#include "Globals.h"
#include "RenderGraph/PipelineCache.h"
#include "State.h"

namespace Testing
{
	namespace
	{
		// Consecutive ready game frames before the world counts as ready, so it comes at the same game time with any snapshot cadence.
		constexpr std::uint32_t kReadyFrames = 30;

		// Lifecycle state, guarded by the run's lock.
		bool inLoad = false;             // a load started and the world is not ready yet
		bool loadingScreenSeen = false;  // this load showed the loading menu
		bool heldFrameSeen = false;      // this load drew a world frame under the kept loading menu
		bool worldReady = false;
		std::uint32_t worldReadyPresent = 0;  // the Present count then
		bool neverRouted = false;  // native: the render thread has not run since world-ready
		std::uint32_t readyFrames = 0;
		std::uint32_t lifecycleFrame = 0;      // the step clock at the previous UpdateLifecycle
		std::uint64_t loadingScreenCalls = 0;  // SetLoadingScreenActive calls seen at the previous UpdateLifecycle
		double loadTimerStart = -1.0;          // when the wait for world-ready started; below zero: none

		// FPS over the last second.
		double fpsWindowStart = 0.0;
		std::uint32_t fpsWindowFrames = 0;

		/** @brief Whether the configuration waits for a load: then the load timeout applies. */
		bool LoadExpected(const Config& a_config)
		{
			const auto isLoadMilestone = [](std::string_view a_name) { return a_name == "load-start" || a_name == "loading-screen" || a_name == "held-frame" || a_name == "world-ready"; };
			if (isLoadMilestone(a_config.expectReach))
				return true;
			return std::ranges::any_of(a_config.steps, [&](const Step& a_step) { return isLoadMilestone(a_step.at); });
		}

		/** @brief The phase from the milestones and the load state. Caller holds the lock. */
		void UpdatePhase(RunState& a_run)
		{
			if (!a_run.outcome.empty()) {
				a_run.phase = "exiting";
				return;
			}
			if (!FindMilestone("data-loaded"))
				a_run.phase = "boot";
			else if (!FindMilestone("shaders-ready"))
				a_run.phase = "compiling";
			else if (inLoad)
				a_run.phase = "loading";
			else if (worldReady)
				a_run.phase = "world";
			else
				a_run.phase = "menu";
		}

		/** @brief Starts a load: load-start recorded, the world no longer ready. Caller holds the lock. */
		void BeginLoad(std::uint32_t a_frame)
		{
			if (inLoad)
				return;
			inLoad = true;
			loadingScreenSeen = false;
			heldFrameSeen = false;
			worldReady = false;
			neverRouted = false;
			readyFrames = 0;
			loadTimerStart = Now();
			RecordMilestone("load-start", a_frame);
		}

		std::string LastMilestone(const RunState& a_run) { return a_run.occurrences.empty() ? std::string("none") : a_run.occurrences.back().name; }
	}

	void OnSkseMessage(std::uint32_t a_type)
	{
		auto& run = Run();
		switch (a_type) {
		case SKSE::MessagingInterface::kPostPostLoad:
			Providers::Register();
			if (Configured()) {
				// The commands' game work runs at the main tick through the game-thread queue. VR has no main tick.
				if (REL::Module::IsVR())
					Finish("failed", "VR has no main-thread tick for the test commands", 0u);
			}
			return;
		case SKSE::MessagingInterface::kDataLoaded:
			{
				Providers::RegisterDevBenchTool();
				std::vector<std::string> missing;
				{
					std::scoped_lock lock(run.mutex);
					if (!run.configured)
						return;
					RecordMilestone("data-loaded", run.frame);
					UpdatePhase(run);
					for (const auto& step : run.config.steps)
						if (!step.command.empty() && !HasCommand(step.command))
							missing.push_back(step.command);
				}
				for (const auto& name : missing)
					logger::warn("[TEST] a step runs '{}', which no one registered; that step will fail", name);
				return;
			}
		case SKSE::MessagingInterface::kPreLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			{
				std::scoped_lock lock(run.mutex);
				if (!run.configured || !FindMilestone("main-menu"))
					return;
				BeginLoad(run.frame);
				UpdatePhase(run);
				return;
			}
		default:
			return;
		}
	}

	void UpdateLifecycle(std::uint32_t a_frame, std::uint32_t a_renderFrame)
	{
		auto* state = globals::state;
		const bool mainMenu = state && state->isMainMenuOpen;
		const bool loading = state && state->isLoadingMenuOpen;
		const bool held = Holds::Any();
		const auto calls = RenderGraph::Frame::Driver::LoadingScreenCalls();
		bool playerReady = false;
		if (!loading && !mainMenu) {
			// The player's cell attached and their 3D loaded: the world around them is drawn.
			auto* player = CS_ENGINE_READ(Player, RE::PlayerCharacter::GetSingleton());
			auto* cell = player ? player->GetParentCell() : nullptr;
			playerReady = cell && cell->IsAttached() && player->Get3D() != nullptr;
		}

		auto& run = Run();
		std::scoped_lock lock(run.mutex);
		const auto advanced = a_frame - std::exchange(lifecycleFrame, a_frame);
		run.frame = a_frame;
		run.renderFrame = a_renderFrame;
		const double now = Now();
		++fpsWindowFrames;
		if (now - fpsWindowStart >= 1.0) {
			run.fps = fpsWindowFrames / (now - fpsWindowStart);
			fpsWindowStart = now;
			fpsWindowFrames = 0;
		}
		if (!run.configured)
			return;

		if (mainMenu && !FindMilestone("main-menu")) {
			RecordMilestone("main-menu", a_frame);
			if (!inLoad)
				loadTimerStart = now;
		}
		// The pipeline cache holds the keys of DCLF's startup step, which starts before the main menu opens: a warm-up run exits here.
		if (FindMilestone("main-menu") && !FindMilestone("pipelines-ready") && !globals::features::drawcallLimitFix.GetPipelinePrecompileProgress().pending &&
			!RenderGraph::PipelineCache::SavePending())
			RecordMilestone("pipelines-ready", a_frame);
		// The game's own loading screen at startup comes before the main menu: it is not a load.
		// Every load calls SetLoadingScreenActive, also a coc nearby, which shows no loading menu.
		const auto newCalls = calls - std::exchange(loadingScreenCalls, calls);
		if (newCalls != 0 && FindMilestone("main-menu")) {
			if (!inLoad)
				logger::info("[TEST] load at frame {}: {} SetLoadingScreenActive call(s) since the previous frame", a_frame, newCalls);
			BeginLoad(a_frame);
		}
		if (loading && FindMilestone("main-menu")) {
			BeginLoad(a_frame);
			if (!loadingScreenSeen) {
				loadingScreenSeen = true;
				RecordMilestone("loading-screen", a_frame);
			}
			// DCLF's load hold names the world frames it keeps the loading menu over.
			if (held && !heldFrameSeen && std::ranges::contains(Holds::List(), std::string("dclf:load-hold-world"))) {
				heldFrameSeen = true;
				RecordMilestone("held-frame", a_frame);
			}
		}
		const bool ready = !loading && !mainMenu && !held && playerReady;
		if (ready) {
			if (!worldReady && (readyFrames += advanced) >= kReadyFrames) {
				worldReady = true;
				worldReadyPresent = a_renderFrame;
				inLoad = false;
				loadTimerStart = -1.0;
				RecordMilestone("world-ready", a_frame);
				neverRouted = RenderGraph::Engine::Native::Active();
			}
		} else {
			readyFrames = 0;
			// Back to a menu or a loading screen from the world: the next ready world is recorded again.
			if (worldReady && (loading || mainMenu))
				worldReady = false;
		}
		// Lockstep renders routed updates on the game thread: there is no render thread to wait for.
		if (neverRouted && (RenderGraph::Engine::Native::RenderThread::Running() || RenderGraph::Mode::Lockstep()))
			neverRouted = false;
		UpdatePhase(run);
	}

	std::optional<std::uint32_t> WorldReadyPresent()
	{
		return worldReady ? std::optional(worldReadyPresent) : std::nullopt;
	}

	bool WorldNeverRouted()
	{
		return worldReady && neverRouted;
	}

	void CheckPhaseTimeouts()
	{
		auto& run = Run();
		std::string reason;
		{
			std::scoped_lock lock(run.mutex);
			if (!run.configured || !run.outcome.empty())
				return;
			const double now = Now();
			if (const auto* dataLoaded = FindMilestone("data-loaded"); dataLoaded && !FindMilestone("shaders-ready")) {
				const auto compile = GetCompileProgress();
				if (!compile.compiling)
					RecordMilestone("shaders-ready", run.frame);
				else if (now - dataLoaded->t > run.config.compileTimeout)
					reason = fmt::format("the shaders did not finish compiling in {:.0f} s ({} of {}); last milestone {}", run.config.compileTimeout, compile.done,
						compile.total, LastMilestone(run));
			}
			// The first load holds its world for DCLF's startup pipelines, so the compile timeout covers them, from shaders-ready.
			const auto* shadersReady = FindMilestone("shaders-ready");
			const auto* pipelinesReady = FindMilestone("pipelines-ready");
			if (reason.empty() && shadersReady && !pipelinesReady && FindMilestone("main-menu") && now - shadersReady->t > run.config.compileTimeout)
				reason = fmt::format("DCLF's startup pipelines did not finish building {:.0f} s after the shaders were ready; last milestone {}", run.config.compileTimeout,
					LastMilestone(run));
			// The load timer runs once the shaders and the startup pipelines are ready: a cold compile in the main menu is the compile phase's.
			if (reason.empty() && pipelinesReady && loadTimerStart >= 0.0 && LoadExpected(run.config)) {
				const double since = (std::max)(loadTimerStart, pipelinesReady->t);
				if (now - since > run.config.loadTimeout)
					reason = fmt::format("the world was not ready {:.0f} s after {}; last milestone {}", run.config.loadTimeout, inLoad ? "the load started" : "the main menu",
						LastMilestone(run));
			}
			UpdatePhase(run);
		}
		if (!reason.empty())
			Finish("never-loaded", std::move(reason), 0u);
	}
}
