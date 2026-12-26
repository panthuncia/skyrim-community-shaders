#pragma once

// NVIDIA Nsight Aftermath.
//
// A GPU fault reaches us as VK_ERROR_DEVICE_LOST and nothing else: no shader, no draw, no
// indication of which of several thousand dispatches per frame was the one that hung. Aftermath
// asks the driver for a post-mortem dump instead, naming the faulting shader and the last markers
// the GPU retired.
//
// Compiled out entirely unless the AFTERMATH build option is on (CS_ENABLE_AFTERMATH); every entry
// point below is then an inline no-op, so callers need no #ifdef of their own.
namespace Aftermath
{
	/**
	 * @brief Arms GPU crash dump collection.
	 *
	 * Must run before any Vulkan device exists -- the SDK installs itself into the driver at
	 * device creation, and enabling it afterwards silently collects nothing.
	 *
	 * @return Whether crash dump collection is armed.
	 */
	bool Enable();

	/** @brief Whether Enable() succeeded and dumps are being collected. */
	[[nodiscard]] bool IsEnabled();

	/** @brief Registers a_name under a new ORG Vulkan checkpoint ID. Never blocks a crash callback. */
	const void* RegisterGraphCheckpoint(void*, const char* a_name) noexcept;

	/** @brief After a lost device, before the process is ended: waits for the driver to finish its dump, at most 3 seconds. */
	void WaitForDump();
}
