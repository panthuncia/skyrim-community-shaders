#pragma once

#include "EngineFix.h"

/**
 * @brief Attaches a grid cell's land quadrants under the terrain manager's lock.
 *
 * TESObjectLAND::AttachQuadMeshes stores each quadrant node in the land's loaded data before it gives the node its geometry.
 * The main thread attaches a grid cell's land after the cell is in TES's grid (TES::LoadGridCell). The terrain manager update
 * runs beside it on a job thread ("Partial Terrain Manager Update", in "Main update cells") and, after a LOD swap, walks the
 * grid's lands in TES::InitDistantTextureBlending, which reads each stored quadrant node's first child without a null check.
 * The update holds its recursive lock (BGSTerrainManager's BSSpinLock) for the whole walk, so taking the same lock around
 * the attach keeps the walk from seeing a quadrant node that has no geometry yet. Lands of cells outside the grid (the cell
 * loader's preloads on IO threads) are not walked, and attach without the lock.
 *
 * LandQuadBuildFix detours the same function. Either may be the outer one: that one only marks the attach for its own thread.
 */
struct LandAttachLockFix : EngineFix
{
	std::string GetName() override { return "Land Attach Lock Fix"; }

	Result Install() override;
};
