#pragma once

#include "Simulation/Publication.h"
#include "Snapshot/FrameSnapshot.h"
#include "Snapshot/Presented.h"

#include <array>
#include <cstdint>
#include <string>

/**
* @brief Each source of motion is shown one of its own periods late, between two completed samples, by a clock per source: Main (the
* main-thread passes: the camera's position, the player, the mount, the first-person skeleton) and Lane (the simulation lane's steps).
*
* A clock takes (source time, arrival time) once per new sample, on the render thread. Source time maps to wall time by an offset that
* follows arrivals slowly. Each render takes the presentation time now - D, with D = the clock's period plus a margin from its arrival
* jitter, which rises fast and falls slowly. Without the lane both use the main clock's D, so the world and the player stay together.
*
* Everything resets on HistoryBreak, while the game does not run and on non-world frames: the frame is then inactive (alpha 1, the newest
* sample) and the epoch steps, so consumers drop the samples they hold.
*
* A render follows the setting of the snapshot it adopted (FrameSnapshot::motionInterp), so a change never lands mid-frame.
*/
namespace Snapshot::PresentationClock
{
	using Clock = Simulation::Publication::Clock;
	inline constexpr std::size_t kClocks = 2;

	/** @brief Not in lockstep. Any thread. */
	bool Available();

	/** @brief The Motion Interpolation setting as saved. Any thread. */
	bool Setting();
	/** @brief Any thread; the next capture takes it. */
	void SetSetting(bool a_on);
	/** @brief CS_MOTION_INTERP is set, which wins over the setting. Any thread. */
	bool Overridden();
	/** @brief CS_MOTION_INTERP when set, else the setting. Any thread. */
	bool Effective();

	/** @brief Game thread, at each capture, for its snapshot. Render-side consumers read Frame::enabled instead. */
	bool LatchCapture();

	/** @brief One render's values, to copy into a job that blends on another thread. Times are each clock's source seconds. */
	struct Frame
	{
		bool enabled = false;     // the adopted snapshot has interpolation on (FrameSnapshot::motionInterp)
		bool active = false;      // enabled, a world frame, not paused, no history break
		std::uint64_t epoch = 0;  // steps at every reset: samples held from an older epoch are dropped
		std::array<double, kClocks> present{};
		std::array<double, kClocks> newest{};    // each clock's newest sample time
		std::array<double, kClocks> previous{};  // the sample before it (equal to newest with one sample)
		std::uint64_t snapshot = 0;              // the adopted snapshot's id
		double gameTime = 0.0;                   // game seconds at the presentation time on the main clock (GameTime)

		/** @brief 0 at a_from, 1 at a_to, clamped, so a late next sample holds at 1. 1 when inactive or a_to <= a_from. */
		float Alpha(Clock a_clock, double a_from, double a_to) const;
		/** @brief For a_clock's newest sample pair. */
		float NewestAlpha(Clock a_clock) const { return Alpha(a_clock, previous[static_cast<std::size_t>(a_clock)], newest[static_cast<std::size_t>(a_clock)]); }
	};

	/** @brief The source time of a snapshot's camera and Main records: the capture's steady-clock seconds. */
	double MainTime(const FrameSnapshot& a_snapshot);
	double MainTime(const CameraSample& a_sample);
	/** @brief The source time of a step's Lane records. */
	double LaneTime(const Simulation::Publication::Step& a_step);

	/** @brief Render owner, once a render frame before any consumer. Feeds or resets the clocks and fixes this render's presentation times. */
	void BeginRender(const FrameSnapshot& a_snapshot, bool a_historyBreak);

	/** @brief Render owner. */
	const Frame& Current();

	/**
	* @brief Game time at this render's presentation time, lerped on the main clock. It never passes a_snapshot's and never runs back within
	* an epoch. a_snapshot's own when the frame is inactive or BeginRender did not take a_snapshot. Render owner.
	*/
	double GameTime(const FrameSnapshot& a_snapshot);

	/** @brief StepGameTime's state for one consumer. */
	struct GameClock
	{
		double at = 0.0;
		bool started = false;
	};

	/** @brief The game seconds GameTime moved since a_clock's last step, 0 at the first. They sum to the game's seconds. Render owner. */
	double StepGameTime(GameClock& a_clock, const FrameSnapshot& a_snapshot);

	/**
	* @brief A time-driven value (a wind timer, a texture scroll) at this render's game time. a_value is the frame's ticket's, taken at game
	* time a_ticketTime, and a_track holds the tickets' values. The newest when the frame is inactive. Render owner.
	*/
	template <class T, class Traits, std::size_t N>
	T AtGameTime(Presented<T, Traits, N>& a_track, double a_ticketTime, const T& a_value)
	{
		a_track.Push(a_ticketTime, a_value);
		const auto& frame = Current();
		T out = a_value;
		a_track.Evaluate(frame.gameTime, frame.active, out);
		return out;
	}

	/** @brief The camera's position blend's alpha this render (1 without a blend), for the measurement columns. Render owner. */
	void NoteCameraAlpha(float a_alpha);
	float CameraAlpha();

	/** @brief For the log and the Debug section. Any thread. */
	struct Stats
	{
		double periodMs = 0.0, marginMs = 0.0, delayMs = 0.0;
		float alpha = 1.0f;  // the newest sample pair's alpha at the last render (1 while inactive)
		std::uint64_t samples = 0, anchors = 0, lateRenders = 0;
	};
	Stats GetStats(Clock a_clock);
	std::uint64_t Resets();
	/** @brief Whether the last render's frame blended. Any thread. */
	bool Active();
	std::string StatsLine();

	/** @brief What a blend holds entries for, for the Debug section. */
	enum class Held : std::uint8_t
	{
		Rows,               // DCLF's row blend entries
		Palettes,           // DCLF's palette block blend entries
		Lights,             // Light Limit Fix's light and actor keys
		Grass,              // Grass Collision's actor keys
		TextureTransforms,  // texture transform values lerped by the last upload
		Count
	};
	/** @brief Any thread. */
	void NoteHeld(Held a_kind, std::uint64_t a_count);
	std::uint64_t HeldCount(Held a_kind);
}
