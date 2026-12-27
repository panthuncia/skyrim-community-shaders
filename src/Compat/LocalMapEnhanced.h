#pragma once

#include "Compat/LocalMapLook.h"

// Local Map Enhanced (LocalMapEnhanced.dll) puts its own pixel shader in the game's ISLocalMap effect while its colours are on, and
// takes it out when they are turned off. CS doesn't draw with the effect's shader: it reads the mod's settings file and draws the
// same look with its own ISLocalMap.hlsl. Whether the colours are on is read from the effect (ImageSpace::ReadLocalMapLook).
// The mod's relief shading is not drawn, because it needs the map's depth.

namespace Compat::LocalMapEnhanced
{
	/** @brief Main thread, after Detect and as the map menu opens: reads the mod's settings file. Nothing without the mod. */
	void ReadSettings();

	/** @brief Main thread: the look of the mod's coloured map. */
	const LocalMapLook& Read();
}
