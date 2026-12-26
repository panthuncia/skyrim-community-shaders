#pragma once

#include <functional>

#include "RenderGraph/Frame/FrameDescription.h"

#include <cstdint>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

/**
* @brief The frame driver. At each Renderer::Begin it builds the frame's description and checks the declared frame's taps.
*
* The frame kind is the adopted frame snapshot's (Snapshot/FrameSnapshot.h): a game update's, decided on the game thread from the
* menu stack (MenuManager SE 79938, AE 82075) and the player's 3D, or a frame-only snapshot's published at Begin for a loading
* screen (the serving thread), a Bink tick (SE 87890, AE 90259) or a main-thread frame outside Main::Update. Never from the
* census flags, which are a frame stale.
* FrameAnchors fills each segment's fields and asks for missing recordings, made while the engine draws the shadow maps.
* A tap the description does not cover, or a segment whose tap never fired, is a tap error (NoteTapError).
* OnBegin runs on the beginning thread, inside Renderer::Lock except on native's render thread. The rest is render owner.
*/
namespace RenderGraph::Frame::Driver
{
	/**
	 * @brief Whether a client wants background jobs to take every worker: the scene renderer's load hold, or its play pipeline builds
	 * queued for a load's objects. Set at static initialisation; while null, no client asks.
	 */
	inline bool (*wantsWideBackground)() = nullptr;

	/** @brief Installs the driver's hooks (Engine::InstallGameHooks, after the Bink hooks). Logs the switch's state. */
	void Install();

	/** @brief Renderer::Begin's detour, before the engine's Begin, after the render owner was claimed and the frame clock moved. */
	void OnBegin();

	/**
	* @brief Renderer::Begin's CS part: the render owner's claim, the snapshot's adoption, its resize event (native: applied with CS's
	* resources, RenderThread::ApplyWindowResize), menus and window state, then OnBegin. The detour runs it before the engine's body.
	* Native's render thread runs it alone, without Renderer::Lock, and the engine's body only when it needs it (RenderThread). The
	* other producers park the render thread first, so Begins never overlap.
	*/
	void StartRendererFrame();

	/** @brief The engine's own Renderer::Begin body, without the detour's CS part. Under Renderer::Lock. */
	void EngineBegin(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_flags);

	/**
	* @brief How many ServingThread::SetLoadingScreenActive calls have returned, true or false. Any thread. Every load makes at least
	* one: a coc nearby makes only the false call, with no loading menu.
	*/
	std::uint64_t LoadingScreenCalls();

	/**
	* @brief Whether a loading screen started in the current frame (Current). The engine then drops the rest of the frame's world work, so
	* waits on it are not tap errors. In a Begin the last frame is current until the new one is described. Render owner.
	*/
	bool LoadStartedThisFrame();

	/** @brief Whether a loading screen started in the frame before the current one, for what a Begin does once the new frame is current. Render owner. */
	bool LoadStartedLastFrame();

	/** @brief Marks the calling thread as inside BSMoviePlayer::Tick: a Begin from there begins a Bink frame. */
	class MovieTickScope
	{
	public:
		MovieTickScope();
		~MovieTickScope();
		MovieTickScope(const MovieTickScope&) = delete;
		MovieTickScope& operator=(const MovieTickScope&) = delete;

	private:
		bool outer = false;
		bool outerNext = false;
	};

	/**
	* @brief Marks the calling thread as one that renders published game snapshots (native's render thread): its Begin adopts the
	* newest published snapshot and publishes no frame-only one, as a Begin inside Main::Update's call of Main::DrawFrame does.
	*/
	class GameSnapshotRenderScope
	{
	public:
		GameSnapshotRenderScope();
		~GameSnapshotRenderScope();
		GameSnapshotRenderScope(const GameSnapshotRenderScope&) = delete;
		GameSnapshotRenderScope& operator=(const GameSnapshotRenderScope&) = delete;

	private:
		bool outer = false;
	};

	/**
	* @brief Whether this thread is in a movie tick that has not reached its Begin yet. The tick decodes and clears the framebuffer
	* and the main depth before its Begin, between frames. That work belongs to the Bink frame the tick's Begin starts, not to
	* Current(), which for a movie's first tick is the frame before it (a world frame for a movie played in game).
	*/
	bool MovieFrameNext();

	/** @brief The current frame's description (render owner). Before the first Begin, a main-menu frame with nothing declared. */
	const Description& Current();

	/** @brief The tap errors. What each one means is in kTapErrors (FrameDriver.cpp), in this order. */
	enum class TapError : std::uint8_t
	{
		NotDeclared,
		Repeated,
		NotInDescription,
		Missing,
		SlotMismatch,
		StaleRecording,
		HostSkipped,
		HostMissing,
		LostToBuild,
		InstanceNotDeclared,
		NoPass,
		Refused,
		Untappable,
		Starved,
		Unbacked,
		NotExecuted,
		OwnEpoch,
		MissedSettingsWriter,
		OutsideAdoption,
		ClientInputChanged,
		LateChange,
		EngineDraw,
		EngineWork,
		Uncovered,
		SceneMismatch,
		DrawInputs,
		Untaken,
		Count
	};

	/** @brief "native Vulkan mode" or "native D3D12 mode". Any thread. */
	const char* ModeName();

	/**
	* @brief The mismatch policy, the one place a schedule-versus-engine mismatch is handled. Render owner.
	* With MismatchFatal it stops the game with a message. Otherwise it counts every error. The first of each kind logs the full
	* error with a_where and the frame, and raises a violation warning (RaiseViolationWarning). The caller draws nothing.
	*/
	void NoteTapError(TapError a_error, SegmentId a_segment, std::string_view a_what, const std::source_location& a_where = std::source_location::current());

	/** @brief GPU work reached an engine target with no memory. In release builds each target's first use is logged. Any thread. */
	void NoteUnbackedUse(std::string_view a_target, std::string_view a_what, const std::source_location& a_where = std::source_location::current());

	/**
	* @brief A rule violation the game keeps running past, in builds where MismatchFatal is false. The menu shows a warning
	* for each kind until the game exits. Raising a kind again changes nothing. Any thread.
	*/
	void RaiseViolationWarning(std::string_view a_kind);

	/** @brief The violation kinds raised this session, in the order they first happened. Empty in a clean session. Any thread. */
	std::vector<std::string> ViolationWarnings();

	/** @brief A segment's end tap fired this frame. Returns false for a repeat. Render owner. */
	bool NoteTap(SegmentId a_segment, std::string_view a_tap);

	/** @brief A segment's recording was asked for, in frame a_frame (a_reason names what changed). */
	void NoteRecording(SegmentId a_segment, std::uint64_t a_frame, std::string_view a_reason);

	/** @brief A segment's schedule for a_slot switched to a new description at this Begin. a_lag is frames since the slot began to wait.
	*  Logged at most 16 per segment in 5 s, the rest counted. */
	void NoteSwitch(SegmentId a_segment, std::uint64_t a_frame, std::uint32_t a_slot, std::uint64_t a_lag, std::string_view a_what);

	/** @brief A client's work the running schedule leaves out. Not drawn this frame when FrameAnchors::Place(client).MayLag(), else TapError::Untappable. Render owner. */
	void NoteStepLag(SegmentId a_segment, std::string_view a_client, std::string_view a_what);

	/**
	* @brief Whether a mismatch stops the game: only in builds with CS_STOP_ON_MISMATCH (Dev-Fast, the lab builds made from it, Debug). A build that may
	* reach a player leaves the work out and reports it. CS_ORG_MISMATCH_FATAL overrides.
	*/
	bool MismatchFatal();
}
