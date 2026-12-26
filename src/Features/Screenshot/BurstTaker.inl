// The Screenshot feature's bursts and flicker watches (BurstTaker.h). ScreenshotFeature.cpp includes it at its end: it takes and saves
// its frames with that file's own helpers (SelectCaptureSource, PassSource, SaveScreenshotToDisk).

#include "Features/Screenshot/BurstTaker.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/DrawcallLimitFix.h"
#	include "Features/Screenshot/Burst.h"
#	include "Features/Upscaling.h"
#	include "Snapshot/FrameCamera.h"
#	include "Snapshot/Publication.h"
#	include "State.h"

#	include <algorithm>
#	include <array>
#	include <utility>
#	include <vector>

namespace ScreenshotBurst
{
	namespace
	{
		// Render thread only: the burst taking captures, and the last Presents' times (for its frame time before it started).
		std::shared_ptr<Burst> s_active;
		std::array<double, 32> s_presentMs{};
		std::uint32_t s_presentsTimed = 0;
		std::uint32_t s_lastTimedPresent = ~0u;
	}

	void Taker::RequestBurst(std::filesystem::path a_directory, std::uint32_t a_count, bool a_png, std::uint64_t a_minSnapshot, std::int32_t a_engineTarget)
	{
		auto burst = std::make_shared<Burst>();
		burst->directory = std::move(a_directory);
		burst->engineTarget = a_engineTarget;
		burst->count = a_count;
		burst->png = a_png;
		burst->minSnapshot = a_minSnapshot;
		auto& feature = globals::features::screenshotFeature;
		std::lock_guard lock(feature.requestedPathsMutex);
		feature.requestedPaths.push({ .path = burst->directory, .minSnapshot = a_minSnapshot, .burst = std::move(burst) });
		feature.scriptedInFlight.fetch_add(1, std::memory_order_acq_rel);
	}

	void Taker::RequestWatch(std::filesystem::path a_directory, float a_threshold, bool a_record, std::uint64_t a_minSnapshot)
	{
		auto burst = std::make_shared<Burst>();
		burst->directory = std::move(a_directory);
		burst->png = false;
		burst->watch = true;
		burst->minSnapshot = a_minSnapshot;
		burst->watchState.threshold = a_threshold;
		burst->watchState.record = a_record;
		auto& feature = globals::features::screenshotFeature;
		std::lock_guard lock(feature.requestedPathsMutex);
		feature.requestedPaths.push({ .path = burst->directory, .minSnapshot = a_minSnapshot, .burst = std::move(burst) });
	}

	bool Taker::HoldsQueue(ScreenshotFeature& a_feature)
	{
		auto& queue = a_feature.requestedPaths;
		if (!s_active && queue.front().burst) {
			s_active = std::move(queue.front().burst);
			queue.pop();
		}
		if (!s_active)
			return false;
		if (!s_active->watch)
			return true;
		// A watch never ends, so a burst behind it would wait (and hold the steps that wait for it) until the game exits: it is dropped.
		while (!queue.empty() && queue.front().burst) {
			logger::error("[TEST] burst {}: dropped, a flicker watch holds the Presents for good", queue.front().burst->directory.filename().string());
			queue.pop();
			a_feature.scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
		}
		// A single capture takes its Present from the watch (a shot step, the sun trace's mask shots), which skips that one.
		return queue.empty();
	}

	void Taker::LogShot(const ScreenshotFeature& a_feature)
	{
		if (a_feature.captureWaiting || a_feature.captureOutputPath.empty())
			return;
		// The eye the frame drew with, to compare with the player's place the shot step logged, and in native what DCLF still withholds.
		const auto& camera = Snapshot::FrameCamera::Main();
		const auto& eye = camera.GetCameraPosAdjust();
		const auto& view = camera.GetCameraView();
		logger::info("[TEST] shot {} rendered snapshot {} (render frame {}), eye {:.0f} {:.0f} {:.0f}, view rows ({:.2f} {:.2f} {:.2f}) ({:.2f} {:.2f} {:.2f}) ({:.2f} {:.2f} {:.2f}){}",
			a_feature.captureOutputPath.stem().string(), Snapshot::CurrentId(), Snapshot::Render().frame, eye.x, eye.y, eye.z, view._11, view._12, view._13, view._21,
			view._22, view._23, view._31, view._32, view._33,
			Snapshot::FrameCamera::Owned() ? "; " + DrawcallLimitFix::DescribeLoadHold() + "; " + DrawcallLimitFix::AuditFrameRows() : std::string());
	}

	bool Taker::Take(ScreenshotFeature& a_feature, const std::shared_ptr<Burst>& a_burst, std::string& a_why)
	{
		winrt::com_ptr<ID3D11Texture2D> holder;
		const auto src = SelectCaptureSource(holder, /*forCapture=*/true, a_burst->engineTarget);
		D3D11_TEXTURE2D_DESC srcDesc{};
		if (!DescribeSource(src, srcDesc)) {
			a_why = "no source";
			return false;
		}
		// A burst keeps the source of its first frame: a frame from another (with or without the HUD) is skipped. A watch follows the
		// source and starts its window again.
		if (a_burst->source != src.description) {
			if (!a_burst->watch) {
				a_why = fmt::format("source {}", src.description);
				return false;
			}
			logger::info("[TEST] flicker watch {}: source {} (was {})", a_burst->directory.filename().string(), src.description, a_burst->source);
			a_burst->source = src.description;
			++a_burst->sourceChanges;
		}
		auto shared = std::make_shared<ScreenshotFeature::PendingScreenshot>();
		if (!a_feature.Prepare(*shared, srcDesc, a_burst->directory / fmt::format("f{:03}", a_burst->asked), a_why))
			return false;
		shared->burst = std::make_shared<Entry>(Entry{ .burst = a_burst, .frame = {}, .end = false });
		auto& frame = shared->burst->frame;
		frame.index = a_burst->asked;
		frame.timeMs = NowMs() - a_burst->startMs;
		frame.sourceChanges = a_burst->sourceChanges;
		if (a_burst->watch) {
			const auto& camera = Snapshot::FrameCamera::Main();
			const auto& eye = camera.GetCameraPosAdjust();
			const auto& view = camera.GetCameraView();
			frame.camera = { eye.x, eye.y, eye.z, view._11, view._12, view._13, view._21, view._22, view._23, view._31, view._32, view._33 };
		}
		auto onPixels = [&a_feature, shared](ScreenshotPasses::Pixels&& a_pixels) {
			// A lost capture: the burst gives its frame up by itself.
			if (a_pixels.data.empty())
				return;
			// The frame the render graph's commit copied, which may be a later one than this Present's.
			shared->burst->frame.frame = a_pixels.frame;
			++shared->burst->burst->handed;
			shared->readback = std::move(a_pixels);
			try {
				a_feature.EnqueueScreenshot(std::move(*shared));
			} catch (const std::exception& e) {
				logger::error("Screenshot failed: could not hand off to the screenshot lane: {}", e.what());
			}
		};
		if (ScreenshotPasses::Get().Capture(PassSource(src), std::move(onPixels), true) != ScreenshotPasses::Taken::Yes) {
			a_why = "render graph busy";
			return false;
		}
		logger::debug("Screenshot copied on the render graph from {}", src.description);
		return true;
	}

	void Taker::Step(ScreenshotFeature& a_feature)
	{
		const std::uint32_t present = globals::state->frameCount;
		// Once a Present: a frame may pass here twice.
		if (present != s_lastTimedPresent) {
			s_lastTimedPresent = present;
			s_presentMs[s_presentsTimed++ % s_presentMs.size()] = NowMs();
		}
		if (!s_active)
			return;
		auto& burst = *s_active;
		if (burst.lastPresent == present)
			return;
		burst.lastPresent = present;
		// A frame whose present a load hold keeps back is never on screen, so a burst does not take it (Hooks.cpp's frameEnd).
		if (DrawcallLimitFix::PresentsHeld() && !globals::features::upscaling.IsFrameGenerationActive())
			return;
		// Every capture asked (a frame skipped for each that could not be taken, at most as many as the count): once each is handed to
		// the lane, the lane writes the files after them. A capture the render graph lost is given up after 600 frames.
		if (!burst.watch && (burst.asked == burst.count || burst.attempts >= 2 * burst.count)) {
			if (burst.handed < burst.asked && ++burst.idle < 600)
				return;
			if (burst.handed < burst.asked)
				logger::warn("[TEST] burst {}: {} of {} captures were never read back", burst.directory.filename().string(), burst.asked - burst.handed, burst.asked);
			ScreenshotFeature::PendingScreenshot end;
			end.burst = std::make_shared<Entry>(Entry{ .burst = std::exchange(s_active, nullptr), .frame = {}, .end = true });
			try {
				a_feature.EnqueueScreenshot(std::move(end));
			} catch (const std::exception& e) {
				logger::error("[TEST] burst: could not hand off to the screenshot lane: {}", e.what());
				a_feature.scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
			}
			return;
		}
		if (!burst.started) {
			if (Snapshot::CurrentId() < burst.minSnapshot)
				return;
			winrt::com_ptr<ID3D11Texture2D> holder;
			const auto src = SelectCaptureSource(holder, /*forCapture=*/true, burst.engineTarget);
			// The render graph's ring must be built before the first capture, or the first frames would be skipped.
			if (ScreenshotPasses::Get().IsActive()) {
				ScreenshotPasses::Get().SetRing(kRing);
				if (!ScreenshotPasses::Get().Ready(PassSource(src))) {
					++burst.waited;
					return;
				}
			}
			burst.started = true;
			burst.source = src.description;
			burst.startMs = NowMs();
			// The median frame time of the Presents before this one.
			std::vector<double> intervals;
			const auto timed = std::min<std::uint32_t>(s_presentsTimed, static_cast<std::uint32_t>(s_presentMs.size()));
			for (std::uint32_t i = 1; i < timed; ++i)
				intervals.push_back(s_presentMs[(s_presentsTimed - i) % s_presentMs.size()] - s_presentMs[(s_presentsTimed - i - 1) % s_presentMs.size()]);
			if (!intervals.empty()) {
				std::ranges::nth_element(intervals, intervals.begin() + intervals.size() / 2);
				burst.preFrameMs = intervals[intervals.size() / 2];
			}
			if (burst.watch) {
				logger::info("[TEST] flicker watch {}: every frame from Present {} (snapshot {}, render frame {}) until the game exits, source {}, threshold {:.1f}, {:.2f} ms a frame before",
					burst.directory.filename().string(), present, Snapshot::CurrentId(), Snapshot::Render().frame, burst.source, burst.watchState.threshold, burst.preFrameMs);
			} else {
				logger::info("[TEST] burst {}: {} frames from Present {} (snapshot {}, render frame {}), source {}, {:.2f} ms a frame before, {} frames waited for the readback ring",
					burst.directory.filename().string(), burst.count, present, Snapshot::CurrentId(), Snapshot::Render().frame, burst.source, burst.preFrameMs, burst.waited);
			}
		}
		++burst.attempts;
		std::string why;
		if (burst.watch && a_feature.captureRequested.load()) {
			// A single capture takes this Present (ProcessCaptureRequest).
			++burst.skippedTotal;
			if (burst.skipped.size() < 1000)
				burst.skipped.push_back({ present, "a shot took this Present" });
			return;
		}
		if (Take(a_feature, s_active, why)) {
			++burst.asked;
		} else {
			++burst.skippedTotal;
			// A watch lists its first skips only; it runs for as long as the game does.
			if (!burst.watch || burst.skipped.size() < 1000)
				burst.skipped.push_back({ present, std::move(why) });
		}
	}

	bool Taker::Process(ScreenshotFeature& a_feature, ScreenshotFeature::PendingScreenshot& a_screenshot)
	{
		if (!a_screenshot.burst)
			return false;
		auto& burst = *a_screenshot.burst->burst;
		if (a_screenshot.burst->end) {
			try {
				Write(burst);
			} catch (const std::exception& e) {
				logger::error("[TEST] burst {}: its files could not be written: {}", burst.directory.filename().string(), e.what());
			}
			a_feature.scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
		} else if (burst.watch) {
			ProcessWatchFrame(a_screenshot);
		} else {
			ProcessFrame(a_screenshot);
		}
		return true;
	}

	void Taker::ProcessFrame(ScreenshotFeature::PendingScreenshot& a_screenshot)
	{
		auto& burst = *a_screenshot.burst->burst;
		auto frame = std::move(a_screenshot.burst->frame);
		bool ok = true;
		if (!a_screenshot.readback.data.empty()) {
			ok = ScreenshotPasses::Crop(a_screenshot.readback, a_screenshot.cropX, a_screenshot.cropY, a_screenshot.width, a_screenshot.height, a_screenshot.format,
				a_screenshot.image);
			a_screenshot.readback = {};
		}
		if (ok) {
			DirectX::ScratchImage converted;
			if (const auto* image = PrepareSdrImage(a_screenshot.image, converted))
				frame.grid = Grid(*image);
			if (burst.png) {
				Util::FileHelpers::EnsureDirectoryExists(a_screenshot.outputPath.parent_path());
				if (!SaveScreenshotToDisk(a_screenshot.image, a_screenshot.outputPath, a_screenshot.format, a_screenshot.hdrPngBitDepth, a_screenshot.saveAsHdrPng,
						a_screenshot.saveAsHdrAvif, a_screenshot.saveAsSdrPng))
					logger::error("[TEST] burst {}: frame {} could not be saved", burst.directory.filename().string(), frame.index);
			}
		}
		if (frame.grid.empty())
			logger::error("[TEST] burst {}: frame {} has no grid (format {})", burst.directory.filename().string(), frame.index, static_cast<int>(a_screenshot.format));
		std::scoped_lock lock(burst.mutex);
		burst.width = a_screenshot.width;
		burst.height = a_screenshot.height;
		burst.frames.push_back(std::move(frame));
	}

	void Taker::ProcessWatchFrame(ScreenshotFeature::PendingScreenshot& a_screenshot)
	{
		auto& burst = *a_screenshot.burst->burst;
		WatchFrame entry;
		entry.frame = std::move(a_screenshot.burst->frame);
		if (!a_screenshot.readback.data.empty()) {
			const bool cropped = ScreenshotPasses::Crop(a_screenshot.readback, a_screenshot.cropX, a_screenshot.cropY, a_screenshot.width, a_screenshot.height,
				a_screenshot.format, a_screenshot.image);
			a_screenshot.readback = {};
			if (!cropped)
				return;
		}
		{
			DirectX::ScratchImage converted;
			if (const auto* image = PrepareSdrImage(a_screenshot.image, converted))
				entry.frame.grid = Grid(*image);
		}
		if (entry.frame.grid.empty())
			return;
		entry.image = std::make_shared<DirectX::ScratchImage>(std::move(a_screenshot.image));
		burst.width = a_screenshot.width;
		burst.height = a_screenshot.height;
		const auto event = Observe(burst, std::move(entry));
		if (!event)
			return;
		if (event->save) {
			for (std::size_t i = 0; i < event->window.size(); ++i) {
				const auto path = EventPng(burst, *event, i);
				Util::FileHelpers::EnsureDirectoryExists(path.parent_path());
				if (!SaveSdrScreenshot(*burst.watchState.window[event->window[i]].image, path, true))
					logger::error("[TEST] flicker watch {}: {} could not be saved", burst.directory.filename().string(), path.filename().string());
			}
		}
		RecordEvent(burst, *event);
	}
}

#endif
