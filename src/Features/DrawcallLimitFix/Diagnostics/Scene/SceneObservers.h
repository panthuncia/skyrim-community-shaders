#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneView.h"

#include <utility>

namespace DCLF::Diagnostics
{
	void InstallMirrorParity(bool a_switchable);

	/** @brief Since the last call, newline-terminated, or empty. */
#if defined(CS_NO_DCLF_DIAGNOSTICS)
	inline std::string TakeMirrorParityLines() { return {}; }
#else
	std::string TakeMirrorParityLines();
#endif
}
