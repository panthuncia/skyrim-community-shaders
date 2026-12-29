#pragma once

#include <filesystem>

// Loads the prefixed DXVK DLLs from CommunityShaders/bin for other plugins' D3D11 device, so they do not alias
// Skyrim's process-wide System32 d3d11.dll and dxgi.dll modules. The game itself never runs on DXVK.
namespace DxvkLoader
{
	std::filesystem::path GetRuntimeDir();

	/**
	 * @brief With Vulkan: dxvk_d3d11.dll for other plugins' D3D11 device (ForeignDraws' side device), with the foreign object resolver set,
	 * or null when it cannot load. Loads once. Any thread.
	 */
	HMODULE LoadForForeignDraws();
}
