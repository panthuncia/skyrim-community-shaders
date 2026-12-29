#pragma once

#include "Feature.h"
#include "Features/Screenshot/ScreenshotPasses.h"
#include "RenderGraph/Async/Lanes.h"
#include "Utils/Subrect.h"
#include <DirectXTex.h>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <vector>

namespace ScreenshotBurst
{
	struct Burst;
	struct Entry;
	struct Taker;
}

struct ScreenshotFeature : public Feature
{
	/** @brief An engine target value past RE::RENDER_TARGETS: kCubeFaceTarget + f is face f (0-5) of the water reflection cube. */
	static constexpr std::int32_t kCubeFaceTarget = 1000;

	virtual ~ScreenshotFeature();
	virtual std::string GetName() override { return "Screenshot"; }
	virtual std::string GetDisplayName() override { return T("feature.screenshot.name", "Screenshot"); }
	virtual std::string GetShortName() override { return "Screenshot"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kUtility; }

	/** @brief Returns true, indicating this feature's settings are always visible in the menu. */
	virtual bool IsInMenu() const override;

	/** @brief Draws the ImGui settings UI for screenshot path, format, crop, and hotkey configuration. */
	virtual void DrawSettings() override;
	virtual void LoadSettings(json& a_json) override;
	virtual void SaveSettings(json& a_json) override;
	/** @brief Called after all features are loaded: applies the vanilla screenshot setting. */
	virtual void PostPostLoad() override;
	virtual void SetupResources() override;

	/** @brief Takes a pending capture, then hands finished readbacks to the lane. Render thread, once a Present. */
	void ProcessCaptureRequest();
	/** @brief After the ImageSpace chain, before the UI: copies the clean scene for a user's pending SDR capture or the crop preview. */
	void SnapshotCleanSceneOnGraph();
	/**
	 * @brief Drops a queued vanilla Multi-Screenshot (Ctrl+PrintScreen) while vanilla screenshots are disabled.
	 * Its TestCameraPath mode locks game time to 33 ms per frame, speeding the game up. Call after input dispatch.
	 */
	void SuppressVanillaMultiScreenshot() const;
	/**
	 * @brief Any thread: saves the back buffer of the next Present whose frame renders snapshot a_minSnapshot or newer to a_outputPath (with the
	 * format's extension), for scripted runs. Requests are taken in order, without the user's crop. a_engineTarget (RE::RENDER_TARGETS, or
	 * kCubeFaceTarget + f) copies that target instead of the frame, from a later Present, since a change of source waits for the copy's
	 * registration. a_keep is let go once the file is saved or the capture failed.
	 */
	void RequestCapture(std::filesystem::path a_outputPath, std::uint64_t a_minSnapshot = 0, std::int32_t a_engineTarget = -1, std::shared_ptr<const void> a_keep = {});
	/** @brief Render thread: the user's capture is asked for and not taken yet. */
	bool UserCapturePending() const;
	/** @brief Any thread: a RequestCapture capture is still to be saved. */
	bool ScriptedCapturesPending() const { return scriptedInFlight.load(std::memory_order_acquire) != 0; }
	bool applyCropToScreenshot = true;

	// Settings
	std::string screenshotPath = "Screenshots";
	// HDR PNG quantization (7-16); used when HDR Display captures the back buffer.
	unsigned int hdrPngBitDepth = 11;
	bool hdrUseAvif = false;
	// Strip cICP from HDR PNGs so Discord falls back to the embedded ICC profile.
	bool fixDiscordHdr = true;
	// SDR output.
	bool sdrUsePng = true;
	// After save, put the file path on the clipboard (CF_HDROP).
	bool copyToClipboard = true;
	// Suppress the game's own PrintScreen capture by clearing bAllowScreenShot in memory, and its Multi-Screenshot.
	bool disableVanillaScreenshot = true;

	// Any thread: the user's capture.
	std::atomic<bool> captureRequested{ false };
	// RequestCapture's captures not yet saved or failed.
	std::atomic<std::uint32_t> scriptedInFlight{ 0 };

private:
	struct PendingScreenshot
	{
		DirectX::ScratchImage image;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		uint32_t width = 0;
		uint32_t height = 0;
		std::filesystem::path outputPath;
		bool saveAsHdrPng = false;
		bool saveAsHdrAvif = false;
		bool saveAsSdrPng = false;
		int hdrPngBitDepth = 11;
		bool fixDiscordHdr = true;
		bool copyToClipboard = true;
		bool notify = true;  // the in-game "saved" message
		// The whole source, which the lane crops at cropX, cropY.
		ScreenshotPasses::Pixels readback;
		uint32_t cropX = 0;
		uint32_t cropY = 0;
		std::shared_ptr<ScreenshotBurst::Entry> burst;  // a burst's frame or its end
		std::shared_ptr<const void> keep;               // RequestCapture's
		// A face of the reflection cube: the lane logs its mean colour, which the PNG clips.
		std::int32_t cubeFace = -1;

		/** @brief Copies the crop into image and frees the readback buffer. */
		bool CropReadback();
	};

	// Encodes and saves one at a time, in capture order. Made at the first capture and never destroyed.
	RenderGraph::Frame::JobLane<PendingScreenshot>* screenshotLane = nullptr;
	std::once_flag screenshotLaneMade;
	Util::Subrect::Controller subrect;
	// bAllowScreenShot as loaded from Skyrim.ini, captured before we first override it.
	std::optional<bool> vanillaScreenshotDefault;
	// Taken in order, one a Present.
	struct RequestedCapture
	{
		std::filesystem::path path;
		std::uint64_t minSnapshot = 0;
		std::shared_ptr<ScreenshotBurst::Burst> burst;  // takes the Presents once it is first in the queue
		std::int32_t engineTarget = -1;
		std::shared_ptr<const void> keep = {};  // counted in scriptedInFlight while anything holds it
	};
	std::mutex requestedPathsMutex;
	std::queue<RequestedCapture> requestedPaths;
	// Render thread, from here to previewVisible. The capture being taken; an empty path is the user's.
	std::filesystem::path captureOutputPath;
	std::shared_ptr<const void> captureKeep;
	std::int32_t captureEngineTarget = -1;
	// A request already waited a frame for the scene without the interface.
	bool captureDeferred = false;
	// The graph was busy, so the capture is tried again at the next capture point.
	bool captureWaiting = false;
	// The crop preview is drawn, so the next frame copies the clean scene.
	bool previewVisible = false;
	friend struct ScreenshotBurst::Taker;

	/** @brief Takes the pending capture. Tells the player, or a scripted run's log, when it is lost. */
	void Capture();
	/** @brief False, with a_why, when there is no capture. When the graph is only too busy for it, captureWaiting is set. */
	bool TakeCapture(std::string& a_why);
	/** @brief Fills in the crop, the format and the path. False, with a_why, when there is no source or its format cannot be saved. */
	bool Prepare(PendingScreenshot& a_screenshot, const ScreenshotPasses::Source& a_source, const std::filesystem::path& a_outputPath, std::string& a_why);

	/** @brief Writes bAllowScreenShot:Display in memory from disableVanillaScreenshot, restoring the ini value when off. */
	void ApplyVanillaScreenshotSetting();
	/** @brief Any thread. False, with an error logged, when the lane stopped. */
	bool EnqueueScreenshot(PendingScreenshot&& screenshot);
	/** @brief The lane's job. */
	void ProcessScreenshot(PendingScreenshot& a_screenshot);
	static void ShowInGameNotification(std::string message);
	static void NotifyFailed();
};
