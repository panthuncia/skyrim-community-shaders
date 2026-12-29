#pragma once

// The world objects that Physical Sky's active storms replace, such as the game's flat ash plume over Red Mountain. They stay in the
// scene but are not drawn, in any view, until no active storm names them. The rules match an object's records in the scene mirror: the
// name or the reference of a node above it, or an effect's source texture. The sky root's objects are not the scene's: the sky's own
// capture leaves those out (Features/Sky/SkyNative.cpp).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace SceneRenderer::Api
{
	class InstallContext;
}

namespace DCLF::Integrations::PhysicalSky::StormReplacement
{
	/** @brief Game thread, after PhysicalSky::skyReplacement was published: the next scene pass judges every object again. */
	void Changed();
	/** @brief The integration's install. */
	void Register(Api::InstallContext& a_context);
}
