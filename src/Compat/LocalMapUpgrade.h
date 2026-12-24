#pragma once

// Local Map Upgrade (LocalMapUpgrade.dll) gives the local map colours, a round shape and a lowest opacity. It does so with its own
// pixel shaders in the game's ISLocalMap effect, which CS does not draw with: CS reads the look the mod asks for and draws it with
// its own ISLocalMap.hlsl. The mod sends its look as two functions in an SKSE message, which other mods (a minimap) use to ask for
// a look of their own while they draw.

namespace Compat::LocalMapUpgrade
{
	/** @brief How the local map is drawn. The default is the game's own map. */
	struct Look
	{
		bool colour = false;      // the scene's colours, not black and white
		bool round = false;       // faded to a circle, not to the target's edges
		float minOpacity = 0.0f;  // the lowest opacity, before the fog of war and the fade

		bool operator==(const Look&) const = default;
	};

	/** @brief Main thread, at SKSE's kPostLoad after Detect: listens for the mod's message. Nothing without the mod. */
	void Listen();

	/** @brief Whether the mod's message arrived, so Read follows the mod. Main thread. */
	bool Heard();

	/** @brief Main thread: the look the mod asks for now. The default without the mod. */
	Look Read();

	/** @brief Main thread: reads the mod's settings file again. The mod's settings page writes it. */
	void ReadSettings();
}
