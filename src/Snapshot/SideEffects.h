#pragma once

#include "Snapshot/FrameSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <string>

/**
 * @brief The engine render half's side effects that game code reads, produced by CS on the game thread. The engine's own writes are turned
 * off, so each value has one producer, and an update that is not rendered gets the same values as one that is.
 *
 * Decided at the capture (AfterCapture):
 * - the actor pre-cull (kNotVisible, Actor+0x27C) and kAccumulated of the animated roots DCLF has no verdict for, by a CPU frustum test. It
 *   counts every main camera drawn since the last capture, since the engine too decides the next update's animation from the camera it drew;
 * - the fade enable globals, which come back 20 world updates after a teleport;
 * - the queued decal occlusion tests, all answered "visible";
 * - CS's own engine writes: the character light, ApplyReflections kept off and bEnableImprovedSnow kept false.
 *
 * Written at the copy group's seal, before the main thread's stages 5 to 9 are signalled (AfterGroup): kAccumulated and one fade step of those
 * roots, gFrameCounter, the current camera (414580), the point the master particle systems emit nearest to (SE 524699, AE 411319), and the
 * main thread's render-unsafe bit.
 *
 * The post-render list's Sky, Shared particles and Update grass jobs run on the main thread after the frame-job wait (AtFrameJobsJoined). The
 * main camera's list culls do not run at all. StealthLights.h has the stealth light level's membership.
 */
namespace Snapshot::SideEffects
{
	/** @brief Turns off the engine's writes. Called by Snapshot::InstallHooks. */
	void InstallHooks();

	/** @brief Game thread, right after the snapshot is built and before the render half. */
	void AfterCapture(const FrameSnapshot& a_snapshot);

	/** @brief The main camera a render frame draws, which the next capture counts as a view. Render thread. */
	void PostDrawnView(const FrameSnapshot& a_snapshot, const CameraView& a_view);

	/** @brief Runs the post-render jobs that job threads reached in the update. Main thread, first of the frame-job wait's callbacks. */
	void AtFrameJobsJoined();

	/** @brief Game thread, after the render half ran a_renders times. */
	void AtSeal(std::uint32_t a_renders);

	/** @brief Lets the engine's jobs that wait for stages 5 to 9 run, after writing what they read. Main thread, once per update. */
	void AfterGroup();

	/** @brief The engine's own stage signals inside the render half are skipped. */
	class RenderHalfScope
	{
	public:
		RenderHalfScope();
		~RenderHalfScope();
		RenderHalfScope(const RenderHalfScope&) = delete;
		RenderHalfScope& operator=(const RenderHalfScope&) = delete;
	};

	/** @brief One log line of the counters since the last call. */
	std::string TakeStatsLine();

	/** @brief The calling thread's slot in Skyrim's TLS, or null before it has one. */
	std::byte* EngineTls();
}
