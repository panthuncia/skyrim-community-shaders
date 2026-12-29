#pragma once

#include "EngineFix.h"

/**
 * @brief Gives every copy of a worn addon the same skin.
 *
 * The engine puts an addon in each biped slot that its armour shares with it, and BipedAnim::UpdateParts3D attaches one copy of the
 * model per slot, all in the same place. The race's own skin comes from the slot: the body slot has the race's torso texture, the hands
 * slot its hand texture, and most other slots have none. Unless the addon brings a skin texture of its own, the copies' skin
 * shapes end up with different textures, and a copy in a slot without one keeps the mesh's texture, a human one. The
 * copies are equal in depth, so the draw order decides which one shows. The engine's own order changes too: it follows the free places
 * in the skeleton's child list, so the same outfit can show either skin after its 3D is made again.
 *
 * The engine sets a skin shape's texture and tint in one function (SE 15561 / AE 15739), which gets the slot the texture comes from.
 * The fix passes it the slot of the copy whose skin is right: the race's body slot if the addon is in it, else the lowest slot
 * with a skin. A part with one copy is left alone, and so is an addon with its own skin texture, since its slots all hold that one.
 */
struct BipedCopySkinFix : EngineFix
{
	std::string GetName() override { return "Biped Copy Skin Fix"; }

	Result Install() override;
};
