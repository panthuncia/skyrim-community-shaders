#pragma once

// NVIDIA Nsight Aftermath: the driver's dump after a lost device, which names the faulting shader and the last markers the GPU
// finished. Without the AFTERMATH build option (CS_ENABLE_AFTERMATH) every function here does nothing.
namespace Aftermath
{
	/** @brief Turns the dumps on. Must run before any Vulkan device exists: enabled later, the SDK silently collects nothing. */
	bool Enable();

	[[nodiscard]] bool IsEnabled();

	/** @brief Registers a_name under a new ORG Vulkan checkpoint ID. Never blocks a crash callback. */
	const void* RegisterGraphCheckpoint(void*, const char* a_name) noexcept;

	/** @brief After a lost device, before the process is ended: waits for the driver to finish its dump, at most 3 seconds. */
	void WaitForDump();
}
