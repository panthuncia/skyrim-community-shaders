#pragma once

#include "Features/CameraLatencyFix/InputTap.h"
#include "Features/CameraLatencyFix/LookHooks.h"
#include "Snapshot/FrameSnapshot.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

/**
* @brief CS applies look input itself: at each update's early poll, Apply turns the camera by the counts the poll consumed and clears the
* game's look vector, so nothing in the game or a camera mod applies the same input again. While the camera does not follow look input
* (menus, scenes, other camera states, a seat, a stagger, a package that walks the player), the game applies its look vector as always.
*
* The snapshot carries a LookCamera block, and each render turns the drawn camera by what the game's camera lags CS's angles plus the counts
* read since. What the game puts on top of the look (a camera shake, an animation) stays (LookMath.h).
*
* With third person's yaw unlocked (the setting, or True Directional Movement loaded), free rotation is always on: yaw input turns the
* camera alone, and the character's heading is left to the game and its mods.
*/
namespace CameraLatency::LateLook
{
	/** @brief The largest game-driven turn the presentation blend spreads (radians). A capture that turns further is drawn at once. */
	inline constexpr float kMaxGameTurnBlend = 0.2f;

	/** @brief Why a snapshot carries no correction. */
	enum class LookLock : std::uint8_t
	{
		None,
		Off,       // the setting is off
		NotWorld,  // not a world frame, or paused
		Menu,      // a menu or CS's UI owns the mouse, or the console or dialogue is open
		Camera,    // a camera state that does not follow look input (vanity, furniture, killcam, free camera, transitions)
		Input,     // the player's controls or looking are disabled (scenes, dialogue, scripts)
		Count
	};

	/** @brief Every reason against correcting, as bits. LookCamera::lock names only the first, by the order above. */
	enum LockWhy : std::uint16_t
	{
		kWhyNotWorldFrame = 1u << 0,  // loading, main menu
		kWhyPaused = 1u << 1,
		kWhyNoView = 1u << 2,             // the snapshot has no main camera
		kWhyMenuOwnsLook = 1u << 3,       // OnPollLookOwner
		kWhyUiTakesInput = 1u << 4,       // CS's UI swallows the game's input
		kWhyConsoleOrDialogue = 1u << 5,
		kWhyNotApplied = 1u << 6,         // the update's Apply left look input to the game
		kWhyHeadingHeld = 1u << 7,        // look input does not turn the camera's target now, or the target is neither the player nor the mount
		kWhyNoCamera = 1u << 8,           // no PlayerCamera, player, camera state or camera target
		kWhyCameraState = 1u << 9,        // the camera state is neither first nor third person (nor mounted)
		kWhyKillMove = 1u << 10,
		kWhyAnimCam = 1u << 11,           // ThirdPersonState::toggleAnimCam
		kWhyNoControls = 1u << 12,        // no PlayerControls or ControlMap
		kWhyInputBlocked = 1u << 13,      // PlayerControls::blockPlayerInput
		kWhyLookingDisabled = 1u << 14,   // ControlMap
		kWhyZoom = 1u << 15,              // Toggle POV held in third person: look input zooms (PlayerControlsData::fovSlideMode)
	};

	inline constexpr std::uint8_t kNoCameraState = 0xFF;

	/** @brief The camera's look state at the capture. A snapshot block. */
	struct LookCamera
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::LookCamera;

		LookLock lock = LookLock::Off;
		std::uint16_t lockWhy = 0;                  // LockWhy bits, whatever the setting
		std::uint8_t cameraState = kNoCameraState;  // RE::CameraState
		bool thirdPerson = false;
		bool follows = false;       // CS drives the camera from look input
		bool mounted = false;       // look input turns the player's mount
		bool freeRotation = false;  // third person: look input turns the camera, not its target
		bool yawUnlocked = false;
		bool orbit = false;                              // third person: rotate around the pivot, not the eye
		InputTap::TapCounts consumed{};                  // the counts CS applied through
		float yawPerCount = 0.0f;                        // radians of heading a count of x (positive turns right)
		float pitchPerCount = 0.0f;                      // radians of elevation a count of y (positive looks up)
		float yaw = 0.0f, elevation = 0.0f;              // the camera's angles by CS's reckoning (TargetAngles)
		float cameraYaw = 0.0f, cameraElevation = 0.0f;  // the snapshot camera's angles
		// The look angles the game built the snapshot camera from, before its shake and animation.
		float baseYaw = 0.0f, baseElevation = 0.0f;
		std::array<float, 3> pivot{};
		// The heading and elevation change that Apply did not make: a scripted angle, a mod turning the character, a camera shake. It is summed
		// over a run of captures, so the presentation blend can spread it while look input stays immediate. Run 0: unknown.
		std::uint64_t gameTurnRun = 0;
		std::array<double, 2> gameTurn{};      // radians of heading and elevation since the run started
		std::array<double, 2> gameTurnStep{};  // this capture's part
		std::uint64_t gameTurnPrevious = 0;    // the previous capture's snapshot id when it is in this run

		bool operator==(const LookCamera&) const = default;
	};

	/** @brief The game's look settings CS's gains come from. Game thread. */
	struct LookGains
	{
		float sensitivity = 0.0125f, xScale = 0.02f, yScale = 0.85f, horseMult = 1.0f, fov = 70.0f;
		float lookingSpeed = 0.1f, defaultFov = 80.0f, freeRotationSpeed = 3.0f;
		// Radians a second a look vector of 1 turns the target or, in free rotation, the camera. ReadGains leaves the default.
		float headingSpeed = 3.14159265f;
		bool invertY = false;
		bool mounted = false;
	};
	LookGains ReadGains();

	/** @brief At load. */
	void Install();

	/** @brief For LookHooks. Any thread, after Install. */
	std::vector<LookHooks::OwnHook> OwnHooks();

	/** @brief The setting is on, or True Directional Movement is loaded. Any thread. */
	bool YawUnlocked();

	/** @brief At Install. Any thread. */
	bool TrueDirectionalMovementLoaded();

	/** @brief Applies the look input the update's poll consumed, or leaves it to the game. Game thread, in PlayerCharacter::Update after the poll. */
	void Apply();

	/** @brief Consumes the gamepad's look as the counts that would turn as far. Game poll, after PlayerControls set the look vector. */
	void OnPollDispatched(RE::InputEvent* const* a_events);

	/**
	* @brief Decides who owns look input once a poll dispatched its events, or CS's UI took them (a_uiTook). The camera owns it when the
	* poll set a look vector, a menu when the poll read counts and set none. Without either, the camera keeps it only while the same menus and
	* input contexts are open as when it last had look input. A menu's counts are dropped from the tap. Game poll, before a test's counts.
	*/
	void OnPollLookOwner(bool a_uiTook);

	/** @brief The last poll's owner was a menu, or CS's UI takes input now. Any thread. */
	bool MenuOwnsLook();

	/** @brief Adds the "look" test command's counts to the look vector as the game would for that mouse motion. Game poll, after the dispatch. */
	void ApplyTestLook(std::int32_t a_x, std::int32_t a_y);

	/** @brief a_rotation turned by a_elevation about its own right axis, then by a_yaw about world up (radians, positive right and up). */
	RE::NiMatrix3 Turn(const RE::NiMatrix3& a_rotation, float a_yaw, float a_elevation);

	/**
	* @brief Turns the pose of a_view, the snapshot's main camera as the presentation blend placed it. Third person orbits a_pivot when given
	* (the blended pivot, which goes with a_view's position), else the block's. The caller derives the matrices. False, with a_view untouched,
	* when there is nothing to correct. Render owner, once a render frame.
	*/
	bool Correct(const Snapshot::FrameSnapshot& a_snapshot, bool a_historyBreak, Snapshot::CameraView& a_view, const RE::NiPoint3* a_pivot = nullptr);

	struct LateLookStats
	{
		std::uint64_t renders = 0, corrected = 0, historyResets = 0;
		std::array<std::uint64_t, static_cast<std::size_t>(LookLock::Count)> locked{};
		std::uint64_t LockedBy(LookLock a_lock) const { return locked[static_cast<std::size_t>(a_lock)]; }
		// Renders not corrected for another reason than a lock (LateLook.cpp's Outcome).
		std::uint64_t noBlock = 0, noView = 0, noInput = 0, degenerate = 0;
		std::uint64_t pitchAtLimit = 0;  // corrected renders held at the pitch limit
		double meanCorrectionDeg = 0.0, maxCorrectionDeg = 0.0;
		double meanLagDeg = 0.0, maxLagDeg = 0.0;  // how far the snapshot cameras were behind CS's angles
		// Updates whose Apply turned the camera, and those that left look input to the game.
		std::uint64_t applied = 0, leftToGame = 0;
	};
	LateLookStats GetStats();

	/** @brief Any thread. */
	void LogStatsNow();

	/** @brief Starts recording a row per render, Apply and new snapshot for the diagnostic capture. Drops any earlier one. Any thread. */
	void BeginTrace();

	/** @brief The recording as CSV text, one file a table. */
	struct Trace
	{
		std::string renders;  // late-look/renders.csv
		std::string applies;  // late-look/applies.csv
		std::string updates;  // late-look/updates.csv
		std::uint64_t rendersDropped = 0, appliesDropped = 0, updatesDropped = 0;
	};

	/** @brief Any thread. */
	Trace EndTrace();

	/** @brief Any thread. */
	bool Recording();

	/** @brief late-look.txt: settings, counters, the game's look settings, the last look state and, with a_hooks, LookHooks' scan. Any thread. */
	std::string Report(bool a_hooks);
}
