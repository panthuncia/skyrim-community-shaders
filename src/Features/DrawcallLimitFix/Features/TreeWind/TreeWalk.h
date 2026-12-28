#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

// The tree manager's animation walk as a move writer. Included by the feature's sources.

namespace SceneRenderer::Api
{
	class InstallContext;
}

namespace DCLF::Features::TreeWind::TreeWalk
{
	/**
	 * @brief Pushes a move event after each walked tree's UpdateSelectedDownwardPass (`call [rax + 0x168]`).
	 * That pass shrinks the tree's multibound bound by about 15% with no other event, so without the push placement rows keep the larger
	 * sphere. SE makes the call at SE 26517 +0x10E. AE makes it in the tree manager's near list loop
	 * (AE 27095 +0x315), where the bones' palette and bound change too.
	 */
	void Install(Api::InstallContext& a_context);
	/** @brief Checks the call's bytes before any hook is written, since the thunk replaces the call inline. */
	void Preflight();
}
