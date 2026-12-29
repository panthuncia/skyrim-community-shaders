#pragma once

#include "Snapshot/FrameSnapshot.h"

#include <cstdint>
#include <memory>
#include <source_location>

/**
 * @brief Publication and adoption of frame snapshots (contract: Snapshot/FrameSnapshot.h).
 *
 * The main thread publishes a game update's snapshot at Main::Update's call of Main::DrawFrame, outside Renderer::Lock. A frame outside that
 * call (a loading screen, a movie, the main menu) publishes a frame-only one at its Begin, inside the lock. The two never overlap: the serving
 * thread renders only while the main thread waits in the load coordinator, and the startup logo plays before Main::Update first runs. A
 * publish that finds another under way is fatal.
 *
 * The thread that renders adopts at its frame start, inside Renderer::Lock. Native's render thread adopts without the lock, so every other
 * producer parks it before its own Begin.
 */
namespace Snapshot
{
	/** @brief Reads game data and calls a_builder.Set with the feature's block. Game thread. */
	using CaptureFn = void (*)(Builder& a_builder);

	/** @brief Call at load (PostPostLoad). Captures run in registration order. */
	void RegisterCapture(CaptureFn a_capture);

	/**
	 * @brief For the frames before the first game update, when no snapshot has a block yet. It runs on the frame's thread, so a_capture may read
	 * only what its frame reads. Call at load (PostPostLoad).
	 */
	void RegisterFirstFramesCapture(CaptureFn a_capture);

	/** @brief Game-side work once per game update, after its call of Main::DrawFrame and the frame-job wait. Main thread. */
	using UpdateEndFn = void (*)(const FrameSnapshot& a_snapshot);

	/** @brief Call at load (PostPostLoad). */
	void RegisterUpdateEnd(UpdateEndFn a_fn);

	void InstallHooks();

	/** @brief Who renders a frame that no game update stands for. */
	enum class FrameSource : std::uint8_t
	{
		MainThread,     // outside Main::Update's call of Main::DrawFrame
		LoadingScreen,  // the serving thread's loop (SE 38085, AE 39039)
		Movie,          // BSMoviePlayer::Tick (SE 87890, AE 90259), any thread
	};

	/** @brief Publishes the last snapshot's world data with this frame's kind, menus and events. Renderer::Begin, before Adopt. */
	void CaptureFrame(FrameSource a_source);

	/** @brief Takes the newest published snapshot, if one is new. Renderer::Begin, on the thread that renders. */
	void Adopt();

	/**
	 * @brief Null before the first adoption. Render owner (the thread whose Begin adopted it). A read from another thread while the render thread
	 * runs races its adoption, and each such call site is logged once.
	 */
	const std::shared_ptr<const FrameSnapshot>& Current(std::source_location a_where = std::source_location::current());

	/** @brief Null before the first adoption or when the feature captured none. Render owner. */
	template <FeatureBlock T>
	const T* CurrentBlock(std::source_location a_where = std::source_location::current())
	{
		const auto& snapshot = Current(a_where);
		return snapshot ? snapshot->Block<T>() : nullptr;
	}

	/** @brief True once a snapshot, for state that must hold on a repeat. a_last names the last one. Render owner. */
	inline bool Advanced(UpdateTick& a_last)
	{
		const auto& snapshot = Current();
		if (!snapshot || UpdateTick{ snapshot->id } == a_last)
			return false;
		a_last = { snapshot->id };
		return true;
	}

	/**
	 * @brief The snapshot's events.gameDelta the first time a caller steps for it, else 0. For world state. A clock of visible motion steps by
	 * PresentationClock::StepGameTime. Render owner.
	 */
	inline float StepOnce(UpdateTick& a_last)
	{
		return Advanced(a_last) ? Current()->events.gameDelta : 0.0f;
	}

	/** @brief 0 before the first. Any thread. */
	std::uint64_t CurrentId();

	/** @brief The newest game update's snapshot, for the game half's readers. Never a frame-only one. Null before the first. Game thread. */
	const std::shared_ptr<const FrameSnapshot>& Building();

	struct RenderIdentity
	{
		std::uint64_t frame = 0;              // RenderGraph::FrameClock::BeginFrame
		float delta = 0.0f;                   // wall-clock seconds since the last adoption point
		bool repeat = false;                  // renders the previous frame's snapshot again
		std::uint32_t rendersOfSnapshot = 0;  // of Current(), this one included
		std::uint64_t adoptions = 0;          // of new snapshots so far

		RenderTick Tick() const { return { frame }; }
	};

	/** @brief Render owner. */
	const RenderIdentity& Render();

	/** @brief The time step of visual-only animation: wall-clock, also on repeats, and 0 while the snapshot is paused. Render owner. */
	float VisualDelta();

	/** @brief The game time world state steps by. 0 on a repeat, and what replaced snapshots held is added. Render owner. */
	float GameStep();

	/**
	 * @brief Whether temporal histories break in this frame: a cut, a teleport or a load in the snapshot or in those it replaced, on its first
	 * render. Render owner.
	 */
	bool HistoryBreak();

	/** @brief Whether this thread is inside Main::Update's call of Main::DrawFrame. A Present outside it belongs to no game update. Any thread. */
	bool InGameUpdate();

	/** @brief From the window proc (game thread). Native publishes the size with the next snapshot, and the engine's own resize never runs. */
	void NoteWindowResize(std::uint32_t a_width, std::uint32_t a_height);

	/** @brief True once for each new resize request the adopted snapshot carries. After Adopt, render owner. */
	bool WindowResizeToApply(std::uint32_t& a_width, std::uint32_t& a_height);

	/** @brief The newest game update's snapshot id, 0 before the first. Any thread. */
	std::uint64_t LastGameId();

	/** @brief Waits for the update-rate cap's next slot (State::updateRateCap). Game thread, after a routed update's publish. */
	void PaceGameUpdate();

	/** @brief From the frame driver. Any thread. */
	void OnLoadingScreen(bool a_active);

	/** @brief The loading screens begun this session. Any thread. */
	std::uint64_t LoadEpoch();

	/**
	 * @brief Whether the world is drawn live although an open menu freezes the background. Asked on the main thread at each capture of the menus,
	 * and WorldKeptLive keeps the answer, so a frame's snapshot and Main::DrawFrame agree on it. Registered once, at load.
	 */
	using KeepWorldLiveFn = bool (*)();
	void RegisterKeepWorldLive(KeepWorldLiveFn a_fn);
	/** @brief Main thread. */
	bool WorldKeptLive();
}
