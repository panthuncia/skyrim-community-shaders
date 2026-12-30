#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace DirectX
{
	struct Image;
	class ScratchImage;
}

/**
* @brief A burst captures consecutive rendered frames for the test harness's flicker check (cs-test's `burst` step). The lane reduces each to a
* grid of cell lumas and writes burst.json, grid.bin and, if asked, PNGs into one folder.
*
* A watch (cs-test's `flicker-watch` step) runs until the game exits and scores each frame against the ones just before it. A cell spikes
* when it was steady, moves away for one or two frames and comes back (flicker.py's spike). What it moved just before and after the hold is taken
* off, so continuous motion scores nothing. A tile's spike is its cells' mean spike or that of its mean luma, whichever is larger:
* motion hides the first, but not a whole region that darkens or brightens. A frame whose worst tile is over the threshold is an event: a
* log line, a line in events.jsonl, and PNGs in e<number>/. With Watch::record every frame also goes to record/, to be scored again offline.
*/
namespace ScreenshotBurst
{
	// The grid of cell lumas each frame becomes: 8x8 pixel cells at 1920x1080.
	constexpr std::uint32_t kCellsX = 240;
	constexpr std::uint32_t kCellsY = 135;

	/** @brief The frame a capture copied. */
	struct Rendered
	{
		std::uint32_t present = 0;  // State::frameCount
		std::uint64_t renderFrame = 0;
		std::uint64_t snapshot = 0;
		std::uint32_t rendersOfSnapshot = 0;
		bool repeat = false;
	};

	struct Frame
	{
		std::uint32_t index = 0;
		Rendered frame;
		double timeMs = 0.0;              // from the burst's first
		std::vector<std::uint16_t> grid;  // kCellsY rows of kCellsX cell lumas, times 256; empty when the frame was lost
		std::uint32_t sourceChanges = 0;  // a watch: the source changes before this capture
		std::array<float, 12> camera{};   // a watch: the drawn camera's eye (x, y, z) and view rows
	};

	// A watch's tiles: 5x5 cells, 40x40 pixels at 1080p (flicker.py's TILE_X, TILE_Y).
	constexpr std::uint32_t kTileCells = 5;
	constexpr std::uint32_t kTilesX = (kCellsX + kTileCells - 1) / kTileCells;
	constexpr std::uint32_t kTilesY = (kCellsY + kTileCells - 1) / kTileCells;
	// A two-frame hold with two frames before and two after it.
	constexpr std::size_t kWatchWindow = 6;

	struct WatchFrame
	{
		Frame frame;
		std::shared_ptr<DirectX::ScratchImage> image;  // for an event's PNG
	};

	/** @brief A frame whose worst tile spiked over the threshold. */
	struct WatchEvent
	{
		std::uint64_t number = 0;
		float spike = 0.0f;
		std::uint32_t hold = 1;           // frames the change held before it came back
		std::uint32_t tile = 0;           // the worst tile, row-major in kTilesX
		std::uint32_t tilesOver = 0;      // tiles over the threshold
		std::uint32_t tilesHalf = 0;      // tiles over half the threshold
		std::vector<std::size_t> window;  // the frames involved, oldest first (indices into the watch's window)
		bool consecutive = true;          // the involved frames are consecutive Presents
		float cameraMotion = 0.0f;        // the largest move between two of them (CameraDistance)
		bool save = true;                 // its PNGs are written
	};

	/** @brief On the lane. */
	struct Watch
	{
		float threshold = 20.0f;
		bool record = false;  // about 64 KB a frame
		std::unique_ptr<std::ofstream> recordGrid, recordFrames;
		std::uint64_t recorded = 0;
		std::uint32_t maxSaved = 300;    // events with PNGs
		std::uint32_t quietFrames = 30;  // frames after a saved event before the next one is saved
		std::deque<WatchFrame> window;
		std::optional<std::array<float, kTilesX * kTilesY>> lastOne;  // the previous frame's one-frame spikes, per tile
		std::uint64_t scored = 0;
		std::uint64_t events = 0;
		std::uint64_t cameraEvents = 0;  // spikes while the camera moved away and back, not counted as events
		std::uint64_t movingEvents = 0;  // spikes while the camera moved fast, not counted as events
		std::uint64_t saved = 0;
		std::uint64_t lastSavedIndex = 0;
		float worst = 0.0f;
		std::uint64_t worstEvent = 0;
		std::uint32_t sourceChanges = 0;
	};

	struct Skip
	{
		std::uint32_t present = 0;
		std::string why;
	};

	/** @brief Shared by the render thread, which asks for the captures, and the lane, which reduces them and writes the files. */
	struct Burst
	{
		std::filesystem::path directory;
		std::uint32_t count = 0;
		bool png = true;
		std::uint64_t minSnapshot = 0;
		bool watch = false;                   // no count: captures until the game exits
		std::int32_t engineTarget = -1;       // RE::RENDER_TARGETS, or -1 for the frame
		std::shared_ptr<const void> counted;  // ScriptedCapturesPending counts it until the last frame is written

		// Render thread.
		bool started = false;
		std::uint32_t asked = 0;
		std::uint32_t attempts = 0;  // frames since the first capture
		std::uint32_t lastPresent = ~0u;
		double startMs = 0.0;
		double preFrameMs = 0.0;  // the median frame time of the frames before the burst
		std::string source;
		std::uint32_t sourceChanges = 0;  // a watch follows the source; a burst skips frames from another
		std::vector<Skip> skipped;
		std::uint64_t skippedTotal = 0;  // a watch lists only its first ones

		// The lane.
		std::mutex mutex;
		std::vector<Frame> frames;
		std::uint32_t width = 0, height = 0;
		Watch watchState;
	};

	/** @brief A captured frame, or the burst's end, at which the lane writes its files. */
	struct Entry
	{
		std::shared_ptr<Burst> burst;
		Frame frame;
		bool end = false;
	};

	/** @brief Rec. 601 lumas times 256 of an 8-bit BGRX or RGBA image. Empty for other formats. */
	std::vector<std::uint16_t> Grid(const DirectX::Image& a_image);

	/** @brief Writes burst.json and grid.bin. */
	void Write(Burst& a_burst);

	/** @brief Scores a watch's next frame. The caller saves the PNGs of the event it returns from the window, then calls RecordEvent. */
	std::optional<WatchEvent> Observe(Burst& a_burst, WatchFrame&& a_frame);

	/** @brief The PNG of an event's a_involved-th frame. */
	std::filesystem::path EventPng(const Burst& a_burst, const WatchEvent& a_event, std::size_t a_involved);

	/** @brief Logs the event and appends it to events.jsonl. */
	void RecordEvent(Burst& a_burst, const WatchEvent& a_event);

	double NowMs();
}
