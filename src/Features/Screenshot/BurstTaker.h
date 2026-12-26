#pragma once

#include "Features/ScreenshotFeature.h"

#include <cstdint>
#include <filesystem>
#include <string>

/** @brief The bursts and flicker watches of test runs (Burst.h) inside the Screenshot feature. Not in Release builds (CS_RELEASE_PROFILE). */
namespace ScreenshotBurst
{
	/** @brief Takes a burst's captures. It shares the feature's request queue, readback and lane, so it is the feature's friend. */
	struct Taker
	{
#if defined(CS_RELEASE_PROFILE)
		static bool HoldsQueue(ScreenshotFeature&) { return false; }
		static void Step(ScreenshotFeature&, bool) {}
		static void LogShot(const ScreenshotFeature&) {}
		static bool Process(ScreenshotFeature&, ScreenshotFeature::PendingScreenshot&) { return false; }
#else
		/**
		 * @brief Any thread: a burst of a_count captures of consecutive rendered frames, from the first Present whose frame renders
		 * a_minSnapshot or newer, into a_directory. It waits behind earlier requests and counts as one in ScriptedCapturesPending until
		 * its files are written.
		 */
		static void RequestBurst(std::filesystem::path a_directory, std::uint32_t a_count, bool a_png, std::uint64_t a_minSnapshot, std::int32_t a_engineTarget = -1);

		/**
		 * @brief Any thread: a flicker watch (Watch) into a_directory: every rendered frame from the first Present whose frame renders
		 * a_minSnapshot or newer until the game exits, scored as it arrives; a spike over a_threshold is an event. With a_record, every
		 * frame's grid and drawn camera are also kept (Watch::record). It takes the Presents for good: a later single capture takes its
		 * Present from the watch (which skips that one), a later burst is dropped, and the watch does not count in ScriptedCapturesPending.
		 */
		static void RequestWatch(std::filesystem::path a_directory, float a_threshold, bool a_record, std::uint64_t a_minSnapshot);

		/**
		 * @brief Render thread, with the request queue locked and not empty: starts the burst at its front. True when no single capture
		 * may be taken from it now: a burst takes the Presents until it has its frames. A watch lets single captures through.
		 */
		static bool HoldsQueue(ScreenshotFeature& a_feature);

		/** @brief Render thread, at the capture point: the active burst's next capture, its start, or its end. Works once a Present. With a_shotTaken a single capture takes this Present. */
		static void Step(ScreenshotFeature& a_feature, bool a_shotTaken);

		/** @brief Render thread, after a capture was tried: a scripted shot's line, naming the snapshot its frame rendered (cs-test's cadence comparison reads it). */
		static void LogShot(const ScreenshotFeature& a_feature);

		/** @brief The lane: whether a_screenshot is a burst's, which this then handled. */
		static bool Process(ScreenshotFeature& a_feature, ScreenshotFeature::PendingScreenshot& a_screenshot);

	private:
		/** @brief One capture of the burst. False, with a_why, when the frame cannot be taken. */
		static bool Take(ScreenshotFeature& a_feature, const std::shared_ptr<Burst>& a_burst, std::string& a_why);
		/** @brief A frame's grid (and PNG). */
		static void ProcessFrame(ScreenshotFeature::PendingScreenshot& a_screenshot);
		/** @brief A watch's frame: its grid, its score, and an event's PNGs and line. */
		static void ProcessWatchFrame(ScreenshotFeature::PendingScreenshot& a_screenshot);
#endif
	};
}
