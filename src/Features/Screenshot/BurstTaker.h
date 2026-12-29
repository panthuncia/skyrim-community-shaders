#pragma once

#include "Features/ScreenshotFeature.h"

#include <cstdint>
#include <filesystem>
#include <string>

/** @brief The bursts and flicker watches of test runs (Burst.h). Not in Release builds (CS_RELEASE_PROFILE). */
namespace ScreenshotBurst
{
	/** @brief It shares the feature's request queue, readback and lane, so it is the feature's friend. */
	struct Taker
	{
#if defined(CS_RELEASE_PROFILE)
		static bool HoldsQueue(ScreenshotFeature&) { return false; }
		static void Step(ScreenshotFeature&, bool) {}
		static void LogShot(const ScreenshotFeature&) {}
		static bool Process(ScreenshotFeature&, ScreenshotFeature::PendingScreenshot&) { return false; }
#else
		/**
		 * @brief Any thread: captures a_count consecutive rendered frames into a_directory, from the first Present whose frame renders
		 * a_minSnapshot or newer. It waits behind earlier requests and counts as one in ScriptedCapturesPending.
		 */
		static void RequestBurst(std::filesystem::path a_directory, std::uint32_t a_count, bool a_png, std::uint64_t a_minSnapshot, std::int32_t a_engineTarget = -1);

		/**
		 * @brief Any thread: scores every rendered frame until the game exits; a spike over a_threshold is an event. With a_record, every frame's
		 * grid and drawn camera are kept too. A later single capture takes its Present from the watch and a later burst is dropped. It does
		 * not count in ScriptedCapturesPending.
		 */
		static void RequestWatch(std::filesystem::path a_directory, float a_threshold, bool a_record, std::uint64_t a_minSnapshot);

		/** @brief With the request queue locked and not empty: starts the burst at its front. True when no single capture may be taken now. Render thread. */
		static bool HoldsQueue(ScreenshotFeature& a_feature);

		/** @brief The active burst's next capture, its start, or its end, once a Present. With a_shotTaken a single capture takes this Present. Render thread. */
		static void Step(ScreenshotFeature& a_feature, bool a_shotTaken);

		/** @brief After a capture was tried: a scripted shot's line, which cs-test's cadence comparison reads. Render thread. */
		static void LogShot(const ScreenshotFeature& a_feature);

		/** @brief The lane: whether a_screenshot was a burst's. */
		static bool Process(ScreenshotFeature& a_feature, ScreenshotFeature::PendingScreenshot& a_screenshot);

	private:
		/** @brief False, with a_why, when the frame cannot be taken. */
		static bool Take(ScreenshotFeature& a_feature, const std::shared_ptr<Burst>& a_burst, std::string& a_why);
		static void ProcessFrame(ScreenshotFeature::PendingScreenshot& a_screenshot);
		static void ProcessWatchFrame(ScreenshotFeature::PendingScreenshot& a_screenshot);
#endif
	};
}
