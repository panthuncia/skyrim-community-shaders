#pragma once

#include "Snapshot/FrameSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <string>

/**
* @brief The engine render half's side effects that game code reads, produced by CS on the game thread.
*
* The engine's own writes are turned off where that is
* safe, so each value has one producer, and the cadence test mode's skipped updates get the same values as rendered ones.
*
* - Render stages 5 to 9 of the main thread's set are signalled by CS, not where the engine's draws were (AfterGroup): all at
*   the update's copy group's seal, the capture's end (Snapshot/CopyGroup.h).
* - gFrameCounter (State+0x4C, AE 1.7.104 +0x54) moves once per game update, before stage 5, not in Renderer::End.
* - The main thread's render-unsafe bit is cleared before stage 6, not after the world draw.
* - The fade enable globals come back on 20 world updates after a teleport, counted here, not in Main::Draw.
* - The actor pre-cull (kNotVisible, Actor+0x27C) is decided by a CPU frustum test here; the engine's culler is skipped.
* - kAccumulated for the animated references' roots DCLF has no verdict for, from a CPU frustum test, written before stage 5
*   so the next update's animation jobs read it, after the group's fade seeds.
* - Both of those test the capture's main camera and every main camera the render side drew since the last capture (PostDrawnView).
*   The engine's culler decides the next update's animation from the camera it drew, so this keeps its one-update lag.
* - The fade step the main camera's cull gave those roots in view (BSFadeNode::OnVisible's fade part), once per update.
* - The main camera's list culls (DrawWorld_BuildSceneLists, the list accumulation jobs, FirstPersonCulling, the list clears)
*   are not run: the effects above and DCLF produce what game code read of them.
* - The stealth light level's light membership (Snapshot/StealthLights.h).
* - Queued decal occlusion tests are answered "visible" here; the pending array is cleared before the render half.
* - The post-render list's Sky, Shared particles and Update grass jobs run on the main thread after the frame-job wait, once per
*   main iteration (AtFrameJobsJoined); on job threads they only count.
* - The current camera (414580), which the depth-of-field modifier instances read, is the world camera from stage 5 on.
* - The point the shared (master) particle systems emit nearest to (SE 524699, AE 411319) is the world camera's position from stage 5 on.
* - CS's own per-update engine writes, after the capture: the
*   character light (Subsurface Scattering's settings), ApplyReflections kept off and
*   bEnableImprovedSnow kept false.
*/
namespace Snapshot::SideEffects
{
	/** @brief Turns off the engine's writes listed above. Called by Snapshot::InstallHooks. */
	void InstallHooks();

	/**
	* @brief Game thread, right after the snapshot is built and before the render half: the main iteration's side effects (the main
	* thread's render-unsafe bit for the seal, the decal tests, the fade enable count and CS's own engine writes), then what
	* needs the capture's main camera (the actor pre-cull and the animated roots' verdicts). Every main iteration captures.
	*/
	void AfterCapture(const FrameSnapshot& a_snapshot);

	/**
	* @brief Render thread, once a render frame: the main camera the frame draws (FrameCamera::View()) and the snapshot it draws. The
	* next capture counts what this view shows as in view for the actor pre-cull and the animated roots' verdicts.
	*/
	void PostDrawnView(const FrameSnapshot& a_snapshot, const CameraView& a_view);

	/**
	* @brief Main thread, at the update's frame-job wait, first of its callbacks: the post-render list's Sky, Shared particles and
	* Update grass jobs that job threads reached in the update, run here instead.
	*/
	void AtFrameJobsJoined();

	/** @brief Game thread, at the update's copy group's seal, after the render half ran a_renders times (0 for a skipped update). */
	void AtSeal(std::uint32_t a_renders);

	/**
	* @brief The main thread at the update's copy group's seal, once per update: the engine's jobs that wait for stages 5 to 9 may run.
	* First it writes what they read (kAccumulated and the fade step, the current camera, the frame counter) and clears the main
	* thread's render-unsafe bit. The main thread does not pass the update's frame-job wait before it.
	*/
	void AfterGroup();

	/** @brief Marks the render half on the game thread, so the engine's own stage signals inside it are skipped. */
	class RenderHalfScope
	{
	public:
		RenderHalfScope();
		~RenderHalfScope();
		RenderHalfScope(const RenderHalfScope&) = delete;
		RenderHalfScope& operator=(const RenderHalfScope&) = delete;
	};

	/** @brief The counters since the last call, as one log line, or empty outside native. */
	std::string TakeStatsLine();

	/** @brief The calling thread's slot in Skyrim's TLS (the module's TLS directory index), or null before it has one. */
	std::byte* EngineTls();
}
