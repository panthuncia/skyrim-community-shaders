#pragma once

// The drawn camera (Snapshot::FrameCamera::View()) for the render side's tests: its planes and its portal programs.

#include "Snapshot/FrameCamera.h"
#include "Snapshot/ShadowCameras.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RE/N/NiTransform.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace DCLF::Portals
{
	/** @brief The planes NiCullingProcess::SetFrustum builds. False for an invalid view. Any thread. */
	inline bool ViewPlanes(const ::Snapshot::CameraView& a_view, ShadowCameras::Planes& a_out)
	{
		if (!a_view.valid)
			return false;
		RE::NiTransform world;
		world.rotate = a_view.rotation;
		world.translate = a_view.position;
		world.scale = 1.0f;
		ShadowCameras::FrustumPlanes(a_view.frustum, world, a_out);
		return true;
	}

	/** @brief The drawn camera's planes. Render owner. */
	inline bool DrawnPlanes(ShadowCameras::Planes& a_out) { return ViewPlanes(::Snapshot::FrameCamera::View(), a_out); }

	/** @brief The main programs walked at one drawn camera. */
	struct DrawnWalk
	{
		std::uint64_t generation = 0;       // the context whose graph copy was walked
		std::vector<std::uint32_t> words;   // its encoding, in the context's numbering, the drawn camera's planes in the header
		std::vector<std::int32_t> reached;  // the rooms the walk reached, as graph room indexes (-1: not in the graph's list)
		bool unbound = false;               // it reached unbound space
		double ms = 0.0;
	};

	/**
		 * @brief The frame's main programs, from a walk of its context's graph copy at the drawn camera. Null without a copy or a valid view.
		 * One walk per context and camera, shared by every caller. Render owner.
		 */
	std::shared_ptr<const DrawnWalk> DrawnPrograms();

	/** @brief Replaces a_words with DrawnPrograms' words. False, unchanged, without them. Render owner. */
	bool UseDrawnPrograms(std::vector<std::uint32_t>& a_words);
}
