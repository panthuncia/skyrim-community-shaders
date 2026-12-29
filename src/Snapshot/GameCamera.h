#pragma once

#include "Snapshot/FrameSnapshot.h"

/**
 * @brief The camera the game updated with, not the one a render frame draws. Render-side code places, culls and makes things camera-relative
 * with FrameCamera::View() and DrawnEye(), and capture code uses Builder::GameCamera().
 *
 * This header is for the presentation itself and for the few readers that need the game's camera as such, each with a comment saying why.
 */
namespace Snapshot
{
	struct GameCameraAccess
	{
		static const CameraView& Main(const FrameSnapshot& a_snapshot) { return a_snapshot.cameras.Current(ViewId::Main); }

		/** @brief The main camera's sample, for the presentation blend. */
		static const CameraSample& Sample(const FrameSnapshot& a_snapshot) { return a_snapshot.camera; }

		/** @brief The previous game update's sample, invalid for the first. */
		static const CameraSample& PreviousSample(const FrameSnapshot& a_snapshot) { return a_snapshot.previousCamera; }

		/** @brief For the capture. Game thread, before the snapshot is published. */
		static CameraView& MainForCapture(FrameSnapshot& a_snapshot) { return a_snapshot.cameras.current[static_cast<std::size_t>(ViewId::Main)]; }
		static CameraSample& SampleForCapture(FrameSnapshot& a_snapshot) { return a_snapshot.camera; }
		static CameraSample& PreviousSampleForCapture(FrameSnapshot& a_snapshot) { return a_snapshot.previousCamera; }

		/**
		 * @brief The point third person's camera turns around: a vertical axis through the player, at the camera anchor's height. The anchor itself is
		 * on that axis only while the player turns with the camera. In free rotation it stands over the shoulder, about 50 units off. For another
		 * target the anchor stays the pivot. Game thread.
		 */
		static RE::NiPoint3 OrbitPivot(const RE::NiAVObject& a_anchor, const RE::Actor* a_target)
		{
			RE::NiPoint3 pivot = a_anchor.world.translate;
			if (a_target && a_target->IsPlayerRef()) {
				pivot.x = a_target->data.location.x;
				pivot.y = a_target->data.location.y;
			}
			return pivot;
		}
	};
}
