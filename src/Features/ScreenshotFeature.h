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

	/** @brief The screenshot lane is never destroyed: nothing is waited for here. */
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
	/** @brief Called after all features are loaded: the vanilla screenshot setting, and the render graph's Capture anchor. */
	virtual void PostPostLoad() override;
	/** @brief Registers the render graph's capture copy (ScreenshotPasses). */
	virtual void SetupResources() override;

	/**
	 * @brief Executes Capture() if one is pending, then hands finished GPU readbacks to the screenshot lane. Render thread, once a Present:
	 * a capture that waits for the next frame's clean scene counts the calls.
	 */
	void ProcessCaptureRequest();
	/**
	 * @brief At the end of the ImageSpace chain, before the UI: the clean scene of a user's pending SDR capture, or of the crop preview,
	 * is copied on the render graph (ScreenshotPasses).
	 */
	void SnapshotCleanSceneOnGraph();
	/**
	 * @brief Drops a queued vanilla Multi-Screenshot (Ctrl+PrintScreen) while vanilla screenshots are disabled.
	 * Its TestCameraPath mode locks game time to 33 ms per frame, speeding the game up. Call after input dispatch.
	 */
	void SuppressVanillaMultiScreenshot() const;
	/**
	 * @brief Any thread: the back buffer of the next Present whose frame renders snapshot a_minSnapshot or a newer one (0: the next
	 * Present) saved to a_outputPath (its extension replaced by the format's), for scripted runs that must tie a capture to a frame
	 * (DCLF's test harness, dclf:shot=, cs-test's shots). Later requests wait behind it. With a_engineTarget (an
	 * RE::RENDER_TARGETS index) the shot copies that engine render target as it is at the capture point, not the frame; a
	 * change of source waits for the copy's registration, so the shot is of a later Present. kCubeFaceTarget + f copies face f
	 * of the water reflection cube instead. The user's crop does not apply. a_keep is let go once the file is saved or the capture failed.
	 */
	void RequestCapture(std::filesystem::path a_outputPath, std::uint64_t a_minSnapshot = 0, std::int32_t a_engineTarget = -1, std::shared_ptr<const void> a_keep = {});
	/** @brief Any thread: whether a RequestCapture capture is still to be saved (requested, read back or being encoded). */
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

	// Any thread: the user's capture (the hotkey, the button).
	std::atomic<bool> captureRequested{ false };
	// RequestCapture's captures not yet saved (or failed): the test runner's exit waits for them.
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
		// Suppress the game's own PrintScreen capture by clearing bAllowScreenShot in memory.
		bool disableVanillaScreenshot = true;
		bool notify = true;  // the in-game "saved" message (not for RequestCapture's)
		// A render-graph readback (ScreenshotPasses) of the whole source, which the lane crops at cropX, cropY.
		ScreenshotPasses::Pixels readback;
		uint32_t cropX = 0;
		uint32_t cropY = 0;
		std::shared_ptr<ScreenshotBurst::Entry> burst;  // a burst's frame or its end: the lane hands it to the burst
		std::shared_ptr<const void> keep;               // RequestCapture's
		// A face of the water reflection cube (kCubeFaceTarget): the lane logs its mean colour, which the PNG clips.
		std::int32_t cubeFace = -1;
	};

	// The encodes and saves, one at a time in capture order, as background tasks. Made at the first capture and never destroyed:
	// the feature lives as long as the process.
	RenderGraph::Frame::JobLane<PendingScreenshot>* screenshotLane = nullptr;
	std::once_flag screenshotLaneMade;
	Util::Subrect::Controller subrect;
	// bAllowScreenShot as loaded from Skyrim.ini, captured before we first override it.
	std::optional<bool> vanillaScreenshotDefault;
	// RequestCapture's paths and the snapshot each must render, taken in order by the next Presents (one a Present).
	struct RequestedCapture
	{
		std::filesystem::path path;
		std::uint64_t minSnapshot = 0;
		std::shared_ptr<ScreenshotBurst::Burst> burst;  // a burst, which takes the Presents once it is the first in the queue
		std::int32_t engineTarget = -1;                 // the engine render target the shot copies, or -1 for the frame
		std::shared_ptr<const void> keep = {};          // RequestCapture's a_keep, counted in scriptedInFlight while anything holds it
	};
	std::mutex requestedPathsMutex;
	std::queue<RequestedCapture> requestedPaths;
	std::filesystem::path captureOutputPath;  // render thread: the path Capture() saves to (empty: the user's capture, BuildScreenshotPath)
	std::shared_ptr<const void> captureKeep;  // render thread: the request's, of that capture
	std::int32_t captureEngineTarget = -1;    // render thread: the engine render target that capture copies, or -1 for the frame

	// Render thread only: a request already waited one frame for its pre-UI snapshot.
	bool captureDeferred = false;
	// Render thread only: the graph was busy, so the capture is tried again at the next capture point, with its path.
	bool captureWaiting = false;
	// Render thread only: set while the crop preview is drawn so the next frame snapshots the clean scene.
	bool previewVisible = false;
	friend struct ScreenshotBurst::Taker;

	/** @brief Whether this frame's scene is wanted without the interface. Takes the preview's wish. */
	bool WantsCleanScene();
	/** @brief Takes the pending capture and tells the player, or the log of a scripted run, when it is lost. */
	void Capture();
	/** @brief Capture()'s work. False, with a_why, when there is no capture; when the graph is only too busy for it, captureWaiting is set. */
	bool TakeCapture(std::string& a_why);
	/**
	* @brief Fills a_screenshot for a source of a_source's size and format: the crop, how it is saved and where. An empty a_outputPath is
	* the user's capture (BuildScreenshotPath, the clipboard and the "saved" message). False, with a_why, when the format cannot be saved.
	*/
	bool Prepare(PendingScreenshot& a_screenshot, const D3D11_TEXTURE2D_DESC& a_source, const std::filesystem::path& a_outputPath, std::string& a_why);

	/** @brief Writes bAllowScreenShot:Display in memory from disableVanillaScreenshot, restoring the ini value when off. */
	void ApplyVanillaScreenshotSetting();
	/** @brief Hands a capture to the lane. Any thread. */
	void EnqueueScreenshot(PendingScreenshot&& screenshot);
	/** @brief The lane's job: a capture's crop, encode and save, or a burst's entry. */
	void ProcessScreenshot(PendingScreenshot& a_screenshot);
	static void ShowInGameNotification(std::string message);
	static void NotifyFailed();
};
