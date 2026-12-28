#pragma once

#include "EngineFix.h"

/**
 * @brief Gives grass generation a random generator of its own, so a cell grows the same plants on every load.
 *
 * The engine generates a cell's grass on its IO thread (BGSGrassManager::AddCellGrass, SE 15204 / AE 15372). It seeds the random
 * generator with the cell's X times its Y, then draws a number for every density test, position, height and rotation, so that the
 * same cell always gets the same grass. But that is the game's one generator, which every thread draws from without a lock. Each
 * number another thread takes meanwhile shifts the rest of the cell's sequence, and the cell grows other plants in other places.
 * How often that happens depends on what else runs during the load.
 *
 * While a thread generates a cell, its seed and its draws go to a generator that only it uses. The seed and the algorithm are the
 * engine's, so the grass is what the engine places when nothing disturbs it. Grass also no longer reseeds the game's own numbers.
 */
struct GrassPlacementFix : EngineFix
{
	std::string GetName() override { return "Grass Placement Fix"; }

	Result Install() override;
};
