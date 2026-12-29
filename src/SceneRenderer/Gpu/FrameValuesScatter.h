#pragma once

// Copies the upload job's staged rows into the scene set's frame value buffers (FrameValuesScatterCS.hlsl).

#include "RenderGraph/BufferRef.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace org
{
	class RenderPass;
}

namespace SceneRenderer::Api
{
	class PassContext;
}

namespace SceneRenderer::FrameValuesScatter
{
	/** @brief Null before the scene's set is made. For the shadow and depth epochs. */
	std::shared_ptr<org::RenderPass> MakePass(const Api::PassContext& a_context);

	// Must match FrameValuesScatterCS.hlsl.
	inline constexpr std::uint32_t kChunkBytes = 16384;
	inline constexpr std::uint32_t kGroups = 256;     // of 64 threads. Each group copies every kGroups-th chunk
	inline constexpr std::uint32_t kLatchBytes = 16;  // the header's view and offset, 0 when the run copies nothing

	/**
	 * @brief The start of the upload's own staging region, followed by a BufferRef per target. Kick writes it with the targets and no chunks.
	 * The upload job writes the table and rows, in its own or the lent overflow region, then view, table and chunks, before it signals.
	 */
	struct Header
	{
		std::uint32_t chunks = 0;
		std::uint32_t view = 0;   // the region holding the chunk table
		std::uint32_t table = 0;  // the chunk table's first byte in that view
		std::uint32_t targets = 0;
	};
	static_assert(sizeof(Header) == 16 && sizeof(RenderGraph::BufferRef) == 8);
	inline constexpr std::uint64_t HeaderBytes(std::size_t a_targets) { return sizeof(Header) + a_targets * sizeof(RenderGraph::BufferRef); }

	/** @brief The places in a staging region. Kick sizes and makes the regions, because the scatter's batch is submitted before the job runs. */
	struct Layout
	{
		std::uint32_t tableAt = 0, tableEntries = 0;
		std::uint64_t dataAt = 0, dataBytes = 0;
		std::uint64_t Bytes() const { return dataAt + dataBytes; }
	};

	/** @brief One copy of at most kChunkBytes, 16-byte aligned at both ends, from the staging region view (FrameValues' AcquireParts). */
	struct Chunk
	{
		std::uint32_t target = 0;
		std::uint32_t dstByte = 0;
		std::uint32_t srcByte = 0;
		std::uint32_t bytes = 0;
		std::uint32_t view = 0;
		std::uint32_t padding[3]{};
	};
	static_assert(sizeof(Chunk) == 32);

	/**
	 * @brief The largest staging region; a larger area is split. On D3D12 an arena chunk of this size or more is a committed buffer, which the
	 * render thread releases in the free slices, so its release must fit a frame's slack. Smaller chunks would share the arena's 32 MB
	 * blocks, whose release costs as much as a large chunk's.
	 */
	inline constexpr std::uint64_t kStagingPartBytes = 4ull << 20;
}
