
#include "Snapshot/PresentationClock.h"

#include "Snapshot/ClockSource.h"
#include "Snapshot/GameCamera.h"
#include "Snapshot/Presented.h"

#include "RenderGraph/Mode.h"
#include "RenderGraph/Native/Native.h"
#include "Simulation/Step.h"
#include "Utils/Switches.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <optional>
#include <utility>

namespace Snapshot::PresentationClock
{
	namespace
	{
		double Seconds(std::chrono::steady_clock::time_point a_time)
		{
			return std::chrono::duration<double>(a_time.time_since_epoch()).count();
		}

		/** @brief Render owner. */
		struct State
		{
			std::array<Source, kClocks> sources{};
			Frame frame{};
			std::uint64_t mainId = 0, laneId = 0;
			bool inactive = true;
			float cameraAlpha = 1.0f;
			// Each adopted snapshot's game seconds and its previous snapshot's, by capture time on the main clock.
			Presented<double, ClockTraits, 4> gameClock;
			std::uint64_t gameClockId = 0;      // the newest snapshot id fed to it
			std::optional<bool> loggedEnabled;  // the adopted value the log last named
		};

		State& Get()
		{
			static State state;
			return state;
		}

		std::atomic<bool> g_setting{ true };

		std::optional<bool> Override()
		{
			static const std::optional<bool> value = []() -> std::optional<bool> {
				if (!Switches::IsSet("CS_MOTION_INTERP"))
					return std::nullopt;
				return !Switches::Off("CS_MOTION_INTERP");
			}();
			return value;
		}

		bool OneClock() { return Simulation::Running() == Simulation::Variant::EngineUpdate; }
	}

	bool Available()
	{
		// Lockstep renders each update right after it, so there is nothing to blend between.
		return !RenderGraph::Mode::Lockstep();
	}

	bool Setting() { return g_setting.load(std::memory_order_relaxed); }

	void SetSetting(bool a_on) { g_setting.store(a_on, std::memory_order_relaxed); }

	bool Overridden() { return Override().has_value(); }

	bool Effective() { return Override().value_or(Setting()); }

	bool LatchCapture() { return Available() && Effective(); }

	float Frame::Alpha(Clock a_clock, double a_from, double a_to) const
	{
		return active ? PairAlpha(present[static_cast<std::size_t>(a_clock)], a_from, a_to) : 1.0f;
	}

	double MainTime(const FrameSnapshot& a_snapshot) { return MainTime(GameCameraAccess::Sample(a_snapshot)); }

	double MainTime(const CameraSample& a_sample) { return static_cast<double>(a_sample.timeNs) * 1e-9; }

	double LaneTime(const Simulation::Publication::Step& a_step) { return a_step.time; }

	void BeginRender(const FrameSnapshot& a_snapshot, bool a_historyBreak)
	{
		auto& state = Get();
		auto& frame = state.frame;
		auto& main = state.sources[static_cast<std::size_t>(Clock::Main)];
		auto& lane = state.sources[static_cast<std::size_t>(Clock::Lane)];
		state.cameraAlpha = 1.0f;
		const bool enabled = a_snapshot.motionInterp;
		frame.enabled = enabled;
		if (std::exchange(state.loggedEnabled, enabled) != enabled)
			logger::info("[PresClock] presentation interpolation {} ({})", enabled ? "on" : "off",
				!Available() ? "off, lockstep" : Overridden() ? "CS_MOTION_INTERP" :
																"the Motion Interpolation setting");
		// An update that closed a pausing menu holds the paused camera. Fed as the first sample, it would stay on screen for the whole delay.
		const bool world = a_snapshot.kind == FrameKind::World && a_snapshot.gameRan && GameCameraAccess::Sample(a_snapshot).valid;
		if (!enabled || !world || a_historyBreak) {
			if (!state.inactive) {
				state.inactive = true;
				++frame.epoch;
			}
			main.Reset();
			lane.Reset();
			frame.active = false;
			state.gameClock.Clear();
			state.gameClockId = 0;
			frame.snapshot = a_snapshot.id;
			frame.gameTime = a_snapshot.gameTime;
			if (enabled && world) {
				state.mainId = a_snapshot.id;
				main.Feed(MainTime(a_snapshot), Seconds(a_snapshot.published), 1);
				if (a_snapshot.sim) {
					state.laneId = a_snapshot.sim->id;
					lane.Feed(LaneTime(*a_snapshot.sim), Seconds(a_snapshot.published), 1);
				}
			}
			return;
		}
		state.inactive = false;
		const double arrival = Seconds(a_snapshot.published);
		if (a_snapshot.id != state.mainId) {
			main.Feed(MainTime(a_snapshot), arrival, state.mainId && a_snapshot.id > state.mainId ? a_snapshot.id - state.mainId : 1);
			state.mainId = a_snapshot.id;
		}
		if (const auto& sim = a_snapshot.sim; sim && sim->id != state.laneId) {
			lane.Feed(LaneTime(*sim), arrival, state.laneId && sim->id > state.laneId ? sim->id - state.laneId : 1);
			state.laneId = sim->id;
		}
		const double now = Seconds(std::chrono::steady_clock::now());
		main.Ease();
		lane.Ease();
		const bool one = OneClock();
		frame.active = main.have;
		for (std::size_t c = 0; c < kClocks; ++c) {
			auto& source = state.sources[c];
			const double delay = one ? main.delay : source.delay;
			frame.present[c] = now - delay - source.offset;
			frame.newest[c] = source.newest;
			frame.previous[c] = source.previous;
			if (source.have && frame.present[c] > source.newest)
				++source.lateRenders;
		}
		// The previous snapshot's game seconds are this one's less its step.
		auto& clock = state.gameClock;
		if (const auto& previous = GameCameraAccess::PreviousSample(a_snapshot); previous.valid && previous.timeNs && previous.id > state.gameClockId)
			clock.Push(MainTime(previous), a_snapshot.gameTime - a_snapshot.gameDelta);
		if (a_snapshot.id > state.gameClockId && GameCameraAccess::Sample(a_snapshot).timeNs) {
			clock.Push(MainTime(a_snapshot), a_snapshot.gameTime);
			state.gameClockId = a_snapshot.id;
		}
		const double before = frame.snapshot ? frame.gameTime : 0.0;
		double gameTime = a_snapshot.gameTime;
		clock.Evaluate(frame.present[static_cast<std::size_t>(Clock::Main)], frame.active, gameTime);
		frame.snapshot = a_snapshot.id;
		frame.gameTime = (std::max)(gameTime, (std::min)(before, a_snapshot.gameTime));
	}

	const Frame& Current() { return Get().frame; }

	double GameTime(const FrameSnapshot& a_snapshot)
	{
		const auto& frame = Get().frame;
		return frame.snapshot == a_snapshot.id ? frame.gameTime : a_snapshot.gameTime;
	}

	double StepGameTime(GameClock& a_clock, const FrameSnapshot& a_snapshot)
	{
		const double now = GameTime(a_snapshot);
		const double step = a_clock.started ? (std::max)(now - a_clock.at, 0.0) : 0.0;
		a_clock.at = a_clock.started ? (std::max)(now, a_clock.at) : now;
		a_clock.started = true;
		return step;
	}

	void NoteCameraAlpha(float a_alpha) { Get().cameraAlpha = a_alpha; }

	float CameraAlpha() { return Get().cameraAlpha; }

	Stats GetStats(Clock a_clock)
	{
		const auto& state = Get();
		const auto& source = state.sources[static_cast<std::size_t>(a_clock)];
		return {
			.periodMs = source.period * 1000.0,
			.marginMs = source.margin * 1000.0,
			.delayMs = source.delay * 1000.0,
			.alpha = state.frame.NewestAlpha(a_clock),
			.samples = source.samples,
			.anchors = source.anchors,
			.lateRenders = source.lateRenders,
		};
	}
}
