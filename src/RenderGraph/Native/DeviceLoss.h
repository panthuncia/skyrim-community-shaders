#pragma once

/**
 * @brief Whether the GPU device was lost. BasicRHI reports a loss (a fault, or a timeline that read UINT64_MAX) once per device,
 * after it logged it, from the thread that saw it.
 */
namespace RenderGraph::Engine::Native::DeviceLoss
{
	/** @brief SKSEPlugin_Load, before any device is made: BasicRHI's loss callback sets the flag. */
	void Install();

	/** @brief Any thread: the device was lost. */
	void Note();

	/** @brief Any thread: whether a device was lost this session. */
	bool Seen();
}
