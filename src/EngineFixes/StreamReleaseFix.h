#pragma once

#include "EngineFix.h"

/**
 * @brief Keeps mods from releasing a game file stream twice.
 *
 * The destructor of CommonLib's RE::BSResourceNiBinaryStream runs the engine's, which closes and releases the stream and leaves
 * the pointer set. CommonLib's smart pointer member then releases it again, which subtracts 0x1000 from a dword in freed game
 * heap memory and can free the stream twice. Other SKSE plugins built on CommonLib that read a file this way do it. This clears
 * the pointer after the engine's destructor, so the second release finds nothing.
 */
struct StreamReleaseFix : EngineFix
{
	std::string GetName() override { return "Stream Release Fix"; }

	Result Install() override;
};
