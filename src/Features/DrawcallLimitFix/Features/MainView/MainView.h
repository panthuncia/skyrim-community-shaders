#pragma once

// MainView: what only the main view's draws use. Its draw passes (MainViewPasses.cpp) and the main pass's points (MainViewPoints.cpp).
// Core keeps what every view shares: the frame commits, BuildDraws, the latched copies, the index pool, the sorts and the revisions.
// It also registers the scene depth (t17). Included by the feature's sources and Features/Manifest.cpp only.

#include "SceneRenderer/Api/Feature.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <cstdint>

namespace DCLF::Features::MainView
{
	// t17: the scene depth CS binds for the main view, which the game or Terrain Blending owns.
	inline constexpr std::uint32_t kSceneDepthRegister = 17;

	Api::Feature Feature();

	void RegisterPasses(Api::InstallContext& a_context);

	void RegisterPrimaryView(Api::InstallContext& a_context);
}
