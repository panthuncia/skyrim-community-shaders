#pragma once

#include <filesystem>

// Loads the prefixed DXVK DLLs from CommunityShaders/bin for other plugins' D3D11 device, so they do not alias
// Skyrim's process-wide System32 d3d11.dll and dxgi.dll modules. The game itself never runs on DXVK.
namespace DxvkLoader
{
	/** @brief Whether the game runs on DXVK. It never does. */
	constexpr bool IsLoaded() { return false; }

	/** @brief Returns the module-relative renderer runtime directory. */
	std::filesystem::path GetRuntimeDir();

	/**
	 * @brief Native Vulkan mode: loads DXVK for other plugins' D3D11 device (ForeignDraws' side device on the native device), with
	 * the foreign object resolver set. The engine never sees it. dxvk_d3d11.dll, or null when it cannot load. Loads once; any thread.
	 */
	HMODULE LoadForForeignDraws();
}
