#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

/**
* @brief The constants of the ORG passes that stand in for the engine's draws, and the engine's own constant buffers.
*
* A pass copies the rows it computed into a per-frame upload ring (Upload) and reads them from there. A frame's chunks are retired
* after Present, so a location is only valid within that frame. A kept recording must read it from its own latch instead of baking it in.
*
* The engine's pool buffers (the 146 that CreateConstantBufferPools makes) are answered from CS memory: a Map of one never
* reaches the native context, and their D3D11 buffers are never written. The maps run on whichever thread drives the immediate
* context, under Renderer::Lock. Uploads and the frame end happen on the render owner thread only.
*/
namespace RenderGraph::Engine::Constants
{
	/** @brief A ByteAddressBuffer at a byte offset. Valid while owner is held, with this frame's contents until the frame retires. */
	struct Location
	{
		std::shared_ptr<const void> owner;  // the ring chunk's frame arena region
		std::uint32_t srvIndex = 0;
		std::uint32_t offset = 0;
		std::uint32_t size = 0;
		std::uint32_t constantView = 0;  // the heap index of a constant buffer view of the same bytes
	};

	/** @brief The render graph is active. */
	bool Active();

	/** @brief Copies a_bytes into this frame's ring, padded to whole rows (at most 64 KiB). Empty when inactive. Render owner. */
	Location Upload(std::span<const std::byte> a_bytes);

	/**
	* @brief What the engine last wrote to its CS b0 buffer. An engine function that prepares a dispatch fills it just before. Empty
	* when it was never written. Valid until the engine's next map of it. Render owner.
	*/
	std::span<const std::byte> EngineComputeRows();

	/** @brief Answers the pool buffers' maps (Tripwire::SetMapHooks). */
	void InstallGameHooks();

	/** @brief After Present, on the presenting thread. */
	void EndFrame();
}
