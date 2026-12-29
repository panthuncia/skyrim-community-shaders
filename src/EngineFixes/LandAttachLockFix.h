#pragma once

#include "EngineFix.h"

/**
 * @brief Attaches a grid cell's land quadrants under the terrain manager's lock.
 *
 * TESObjectLAND::AttachQuadMeshes stores each quadrant node in the land's loaded data before it gives the node its geometry. The main
 * thread does this for cells already in TES's grid. The terrain manager update runs beside it on a job thread ("Partial Terrain Manager
 * Update") and, after a LOD swap, walks the grid's lands in TES::InitDistantTextureBlending, which reads each quadrant node's first child
 * without a null check. The update holds its recursive lock for the whole walk, so the attach takes the same lock. Lands of cells
 * outside the grid (the cell loader's preloads on IO threads) are not walked, and attach without it.
 *
 * LandQuadBuildFix detours the same function. Either may be the outer one: that one only marks the attach for its own thread.
 */
struct LandAttachLockFix : EngineFix
{
	std::string GetName() override { return "Land Attach Lock Fix"; }

	Result Install() override;
};
