#include "Features/CameraLatencyFix/UpdateChain.h"

#include "Features/CameraLatencyFix.h"
#include "Features/CameraLatencyFix/LateLook.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "Simulation/Lane/Lane.h"

#include <atomic>
#include <utility>

namespace CameraLatency::UpdateChain
{
	namespace
	{
		struct State
		{
			// The early poll ran in this update and the job has not run since. Set on the main thread, cleared by the job (serving
			// thread) in the same update: Main::Update joins the frame jobs before the next one.
			std::atomic<bool> polledEarly{ false };
			std::atomic<std::uint64_t> earlyPolls{ 0 }, jobSkips{ 0 }, jobPolls{ 0 }, playerUpdates{ 0 }, lanePolls{ 0 };
			bool polledForLane = false;  // main thread: the player's update polled in this pass, where no frame job does
		};

		State& Get()
		{
			static State state;
			return state;
		}

		std::atomic<bool> g_installed{ false };

		using PollInputDevices_t = void(RE::BSInputDeviceManager*, float);

		void PollInputDevices(RE::BSInputDeviceManager* a_manager, float a_delta)
		{
			static REL::Relocation<PollInputDevices_t> poll{ REL::RelocationID(67315, 68617) };
			poll(a_manager, a_delta);
		}

		/** @brief Whether this update runs the frame jobs: Main::Update starts them only when the game is neither paused nor frozen. */
		bool FrameJobsRun()
		{
			const auto* ui = RE::UI::GetSingleton();
			auto* main = RE::Main::GetSingleton();
			return ui && main && ui->numPausesGame == 0 && !main->GetRuntimeData().freezeTime;
		}

		/** @brief The tail jump to PollInputDevices that ends the serving thread's "Poll controls" job body (SE 35575, AE 36578). */
		std::uintptr_t PollJumpSite()
		{
			return REL::RelocationID(35575, 36578).address() + 0x23;
		}

		// Takes the place of the job's tail jump.
		struct PollControlsJob
		{
			static void thunk(RE::BSInputDeviceManager* a_manager, float a_delta)
			{
				auto& state = Get();
				if (state.polledEarly.exchange(false, std::memory_order_acq_rel)) {
					state.jobSkips.fetch_add(1, std::memory_order_relaxed);
					return;
				}
				state.jobPolls.fetch_add(1, std::memory_order_relaxed);
				PollInputDevices(a_manager, a_delta);
			}
		};

		// PlayerCharacter::Update (VTABLE_PlayerCharacter[0] slot 0xAD), called from Main::UpdatePlayer while the game is not paused.
		struct PlayerUpdate
		{
			static void thunk(RE::PlayerCharacter* a_player, float a_delta)
			{
				auto& state = Get();
				const auto& feature = globals::features::cameraLatencyFix;
				// The job's frame delta (SE 523661, AE 410200), as the job passes it.
				static REL::Relocation<float*> pollDelta{ REL::RelocationID(523661, 410200) };
				// The simulation lane's main-only pass runs no Poll controls job: the input is polled here, whatever the settings, and the
				// job's skip is left alone. Otherwise one early poll an update, and only in an update whose frame jobs run (they would poll
				// again otherwise). CS's look application needs it: the job's poll would hand the game a look vector after Apply.
				const bool early = feature.earlyPoll.Adopted() || (feature.lateLook.Adopted() && InputTap::Installed());
				if (Simulation::Lane::MainPollsInput()) {
					if (auto* manager = RE::BSInputDeviceManager::GetSingleton()) {
						PollInputDevices(manager, *pollDelta);
						state.polledForLane = true;
						state.earlyPolls.fetch_add(1, std::memory_order_relaxed);
					}
				} else if (early && FrameJobsRun() && !state.polledEarly.load(std::memory_order_acquire)) {
					if (auto* manager = RE::BSInputDeviceManager::GetSingleton()) {
						state.polledEarly.store(true, std::memory_order_release);
						PollInputDevices(manager, *pollDelta);
						state.earlyPolls.fetch_add(1, std::memory_order_relaxed);
					}
				}
				LateLook::Apply();
				state.playerUpdates.fetch_add(1, std::memory_order_relaxed);
				func(a_player, a_delta);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	bool SiteIsEngines()
	{
		return LookHooks::IsEngineBranch("the Poll controls job's tail jump", PollJumpSite(), 0xE9);
	}

	void Install()
	{
		SKSE::GetTrampoline().write_branch<5>(PollJumpSite(), PollControlsJob::thunk);
		stl::write_vfunc<0xAD, PlayerUpdate>(RE::VTABLE_PlayerCharacter[0]);
		g_installed.store(true, std::memory_order_release);
		logger::info("[CameraLatencyFix] early poll: hooked PlayerCharacter::Update and the Poll controls job");
	}

	bool Installed()
	{
		return g_installed.load(std::memory_order_acquire);
	}

	void PollIfPlayerDidNot(float a_delta)
	{
		auto& state = Get();
		if (std::exchange(state.polledForLane, false) || !Installed() || !Simulation::Lane::MainPollsInput())
			return;
		if (auto* manager = RE::BSInputDeviceManager::GetSingleton()) {
			PollInputDevices(manager, a_delta);
			state.lanePolls.fetch_add(1, std::memory_order_relaxed);
		}
	}

	ChainStats GetStats()
	{
		const auto& state = Get();
		ChainStats stats;
		stats.earlyPolls = state.earlyPolls.load(std::memory_order_relaxed);
		stats.jobSkips = state.jobSkips.load(std::memory_order_relaxed);
		stats.jobPolls = state.jobPolls.load(std::memory_order_relaxed);
		stats.playerUpdates = state.playerUpdates.load(std::memory_order_relaxed);
		stats.lanePolls = state.lanePolls.load(std::memory_order_relaxed);
		return stats;
	}

	std::vector<LookHooks::OwnHook> OwnHooks()
	{
		std::vector<LookHooks::OwnHook> hooks;
		if (!Installed())
			return hooks;
		const auto poll = REL::Relocation<std::uintptr_t>{ REL::RelocationID(67315, 68617) }.address();
		hooks.push_back({ "Poll controls job's tail jump to PollInputDevices", PollJumpSite(), false, poll });
		const auto vtable = REL::Relocation<std::uintptr_t>{ RE::VTABLE_PlayerCharacter[0] }.address();
		hooks.push_back({ "PlayerCharacter::Update (vtable slot 0xAD)", vtable + 0xAD * sizeof(std::uintptr_t), true, PlayerUpdate::func.address() });
		return hooks;
	}
}
