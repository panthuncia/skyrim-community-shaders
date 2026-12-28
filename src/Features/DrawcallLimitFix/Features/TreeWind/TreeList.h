#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

// The tree manager's list loop, detoured for the owned trees. Included by the feature's sources.

namespace DCLF::Features::TreeWind::TreeList
{
	/**
	 * @brief Detours the tree manager's list loop (AE 27094, from AE 27093 on the main thread).
	 * The loop visits a tree only when its first child's multibound cull result is 1, so TreeAnimation sets the owned trees' results around it.
	 */
	void Install();
	/** @brief Checks the call before any hook is written. It must be a CALL, as the thunk chains. */
	void Preflight();
}
