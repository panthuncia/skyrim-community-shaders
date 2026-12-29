#pragma once

// FlickerScope: a reprojected A-B-A flicker detector for test runs. Not in Release builds.
//
// An instance watches one per-frame texture. It aligns a short ring of analysis frames to one view on the GPU, tests every pixel for
// change that leaves and comes back within maxHold frames, and gates the result per 8x8 cell against a noise floor learnt per cell. It
// reads back a header and the flagged cells, which a CPU worker groups into events in <run>/flickerscope/<name>/events.jsonl. The test
// steps flicker-scope and flicker-scope-stop start and stop instances.

#if !defined(CS_RELEASE_PROFILE)

#	include <cstdint>
#	include <filesystem>
#	include <string>
#	include <string_view>
#	include <vector>

namespace FlickerScope
{
	/** @brief How the ring's frames are aligned to the view under test. */
	enum class Motion : std::uint8_t
	{
		Mv,      // the engine's motion vectors, chained backward and inverted forward
		Camera,  // depth and each frame's camera: exact for static geometry
		None,    // no warp: sources without meaningful motion (shadow maps, UI)
	};

	/** @brief Artifacts written into the analysis copy at known frames, never into the shown frame. */
	struct Injector
	{
		bool enabled = false;
		std::uint64_t seed = 1;
		std::uint32_t period = 120;  // frames between artifacts
		// Kinds, as bits: 1 blank, 2 flash, 4 vanish, 8 blip, 16 shadow.
		std::uint32_t kinds = 31;
	};

	struct Desc
	{
		std::string name;
		// An engine colour target (RE::RENDER_TARGETS) after the ImageSpace chain, or -1: kFRAMEBUFFER before the UI draws.
		std::int32_t sourceTarget = -1;
		Motion motion = Motion::Mv;
		std::uint32_t maxHold = 3;           // 1-8
		float analysisScale = 0.5f;          // of the display size
		float absFloor = 0.05f;              // the smallest cell score that flags, in YCoCg distance (0-1 luma)
		float ratio = 4.0f;                  // a score must pass the cell's noise floor this many times
		float blinkCap = 0.2f;               // a cell that blinks more often does not flag
		float minValid = 0.5f;               // the share of a cell's pixels that must be aligned
		float depthTolerance = 0.03f;        // a reprojected baseline's position may differ by this share of its distance
		std::uint32_t minArea = 2;           // cells a weak event needs
		float strongRatio = 2.5f;            // an event this far over its floor may be one cell
		float minRatio = 2.0f;               // a local event's strongest cell passes its threshold this many times
		std::uint32_t isolationFrames = 30;  // cells that fired this recently are periodic
		std::uint32_t warmFrames = 30;       // tested frames that only learn the floors before any cell may flag
		std::filesystem::path outDir;
		bool fingerprint = true;
		bool dumpFeatures = false;  // every readback into features.bin, for ORGModuleServices' tests/FlickerScope
		Injector injector;
	};

	/**
	* @brief Any thread. Queues a start for the next OnSceneReady, which logs a failure there. False with a_error when the name or every
	* slot is taken, or the graph is off.
	*/
	bool Start(const Desc& a_desc, std::string& a_error);

	/** @brief Any thread. Queues a stop of the named instance, or of all for an empty name. */
	bool Stop(std::string_view a_name, std::string& a_error);

	/** @brief Stops every instance on the render thread, or finishes their files from any other. */
	void StopAtExit();

	/**
	* @brief Render thread, after the end-of-frame effects (Upscaling::AroundEndOfFrame). Applies the queued starts and stops, then runs
	* the instances' passes.
	*/
	void OnSceneReady();

	void RegisterCommands();
}

#else

namespace FlickerScope
{
	inline void OnSceneReady() {}
}

#endif
