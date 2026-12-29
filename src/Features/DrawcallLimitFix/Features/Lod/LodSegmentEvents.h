#pragma once

// The engine's LOD writers. Object LOD's segment events: hooks on the segment writers name each changed shape, and a coordinator
// component samples its drawn ranges again. Core owns the ranges. Terrain LOD's noise texture: its material is captured again.
// See dclf-architecture.md, "Object LOD: segments".

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace DCLF::Features::Lod
{
	void InstallWriteHooks();
	/** @brief Scene lane, the queue's only consumer. */
	std::size_t DrainSegmentEvents(Api::KeySink& a_sink);

	void RegisterSegmentChannel(Api::InstallContext& a_context);
}
