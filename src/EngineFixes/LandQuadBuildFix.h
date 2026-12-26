#pragma once

#include "EngineFix.h"

/**
 * @brief Builds each land quadrant's mesh once per land attach instead of four times.
 *
 * TESObjectLAND::AttachQuadMeshes asks for one quadrant shape at a time, and each request rebuilds all four
 * (normals, tangents, blend weights, a vertex buffer and a CPU copy), keeping the one asked for. Without the fix every land
 * attach builds 16 shapes and keeps 4. It answers a repeat request inside the same attach with the shape already built.
 */
struct LandQuadBuildFix : EngineFix
{
	std::string GetName() override { return "Land Quad Build Fix"; }

	void Install() override;
};
