#pragma once

#include <string>

namespace DCLF::Diagnostics
{
	/**
	 * @brief A capture's drawn-audit.txt: placement rows and palette bones with values no engine transform has, exploded skins, palette
	 * blocks that overlap, and material textures that don't match their imports. It reads CS's own copies only, so it is safe in users'
	 * captures. Render thread.
	 */
	std::string AuditDrawnValues();
}
