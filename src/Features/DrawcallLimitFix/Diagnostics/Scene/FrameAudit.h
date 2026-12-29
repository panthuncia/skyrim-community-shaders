#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <string>

namespace SceneRenderer
{
	struct SceneTables;
}

namespace DCLF::Diagnostics
{
	/**
	 * @brief A capture's drawn-audit.txt: placement rows and palette bones with values no engine transform has, exploded skins, palette
	 * blocks that overlap, and material textures that don't match their imports. It reads CS's own copies only, so it is safe in users'
	 * captures. Render thread.
	 */
	std::string AuditDrawnValues();

	/** @brief A line per object slot, by which a capture's shadow shots name objects. Main thread: it reads engine objects that a_tables keeps alive. */
	std::string SlotTableText(const SceneTables& a_tables);
}
