#pragma once

#include "Snapshot/FrameSnapshot.h"

#include <array>

namespace globals
{
	struct FrameBufferCache;
}

/**
 * @brief The frame camera. The capture computes the main view's matrices as BSGraphics::State::SetCameraData does. The render side makes the
 * engine's per-frame block (VS_PerFrame, b12) from them once per render frame, with its own jitter and with the previous camera it last
 * rendered, so a repeated snapshot has no camera motion and a dropped one reprojects from the camera that was really drawn.
 */
namespace Snapshot::FrameCamera
{
	/** @brief Of the previous frame, for the per-frame block. Row-major. */
	struct Previous
	{
		std::array<float, 16> viewProjUnjittered{};
		RE::NiPoint3 eye{};
	};

	/** @brief Of a row-major 4x4. Zero when singular. */
	std::array<float, 16> Inverse(const std::array<float, 16>& a_m);

	/**
	 * @brief Writes VS_PerFrame's camera rows (c0-c41) as SetCameraData builds them, from row-major matrices. a_jitter is added to the projection's
	 * third row. Without a_previous, c16 and c41 are zero, as for a reflection face. a_out holds 45 float4 rows.
	 */
	void WriteCamera(const std::array<float, 16>& a_view, const std::array<float, 16>& a_proj, const std::array<float, 16>& a_viewProj, const RE::NiPoint3& a_eye,
		std::array<float, 2> a_jitter, const Previous* a_previous, float* a_out);

	/** @brief Game thread, in the capture. */
	void Capture(const RE::NiCamera& a_camera, CameraView& a_view);

	/** @brief Writes the dynamic resolution rows (c43, c44). The ratios are 1, since a screen target has the size of what is drawn into it. */
	void WriteFullSizeRatios(float a_clampOffset, float* a_out);

	/** @brief Builds the frame's camera once its jitter is decided (Main::UpdateJitter). a_jitter is in clip units. Render owner. */
	void BeginRender(std::array<float, 2> a_jitter);

	/** @brief Whether the render side builds the frame camera itself. It always does. */
	constexpr bool Owned() { return true; }

	/** @brief The main view's per-frame block, jittered, which the world passes draw with. Render owner. */
	const globals::FrameBufferCache& Main();

	/** @brief The same camera unjittered, for the sun query and the post chain. Render owner. */
	const globals::FrameBufferCache& Post();

	/** @brief What draws from now on is at the display's size. Render owner. */
	void OnPastUpscale();

	/** @brief Whether the upscaler or PostDisplay has run this render frame. */
	bool PastUpscale();

	/**
	 * @brief The camera the frame is drawn with: the snapshot's, placed by the presentation blend and turned by late look. For render-side readers
	 * that cull or place by the camera. Render owner.
	 */
	const CameraView& View();

	/** @brief View()'s position and the origin of camera-relative space in every shader. Use it for anything a render makes relative. Render owner. */
	RE::NiPoint3 DrawnEye();

	/**
	 * @brief Where the first-person view is drawn from and its members are placed: the drawn camera's position plus the blended offset of the
	 * game's first-person eye, so the view and the members never part. False outside first person. Render owner.
	 */
	bool FirstPersonEye(RE::NiPoint3& a_out);

	/** @brief For cs-test's "campin": every render frame draws from the first pinned frame's camera. What still moves reads the game's. Any thread. */
	void Pin(bool a_pinned);

	/**
	 * @brief The heading turn the third-person player's body is drawn with. Look input turns the player and the camera together. The camera shows
	 * that turn stepped, while the body's records are blended to the presentation time, so without this the body would trail by a part of a step
	 * that changes with every render.
	 */
	struct BodyTurn
	{
		bool valid = false;
		float yaw = 0.0f;      // radians, positive turns right
		RE::NiPoint3 pivot{};  // late look's, on the turn's vertical axis
	};

	/** @brief Valid in third person while the player's heading follows look input. Render owner. */
	const BodyTurn& PlayerBodyTurn();

	/** @brief From a per-frame block's matrix, which is stored transposed. */
	std::array<float, 16> RowMajor(const void* a_blockMatrix);

	/** @brief a_out holds 16 floats. */
	void StoreTransposed(const std::array<float, 16>& a_m, float* a_out);

	/** @brief A per-frame block's CameraPosAdjust and CameraPreviousPosAdjust. */
	struct Eyes
	{
		RE::NiPoint3 eye{};
		RE::NiPoint3 previous{};
	};
	Eyes EyesOf(const globals::FrameBufferCache& a_block);

	/** @brief A main camera move larger than this (game units) is a jump, which the presentation blend does not blend. */
	inline constexpr float kJumpDistance = 1024.0f;

	/** @brief As BeginRender got it. Render owner. */
	std::array<float, 2> Jitter();

	/**
	 * @brief NiCamera::WorldPtToScreenPt3 (AE 70639): a_out's x and y in the port, z the depth. False when the point's w is within a_epsilon (the
	 * engine's tolerance is 1e-5). Any thread.
	 */
	bool WorldToScreen(const CameraView& a_view, const RE::NiPoint3& a_point, RE::NiPoint3& a_out, float a_epsilon);

	/** @brief Sets worldToCam from the view's rotation, position and frustum, as NiCamera keeps it: rows for x, y, depth and w. Any thread. */
	void UpdateWorldToCam(CameraView& a_view);

	/** @brief With a camera's worldToCam and port as the engine holds them. Any thread. */
	bool WorldToScreen(const float (&a_worldToCam)[4][4], const RE::NiRect<float>& a_port, const RE::NiPoint3& a_point, RE::NiPoint3& a_out, float a_epsilon);
}
