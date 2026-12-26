#pragma once

// Imports native images into BasicRHI and the render graph in the layout they rest in.
// The graph takes every image exclusively, and its ledgers carry the image's layout between executions, which needs exactly one
// graph resource per image. Raw imports of an image resting in GENERAL are shared in that layout.

#include "RenderGraph/BufferRef.h"
#include "RenderGraph/Native/NativeInterop.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>

#include <rhi.h>

namespace org
{
	class ExternalTextureResource;
	class Resource;
	struct TextureDescription;
	class VersionedTexture;
}

namespace RenderGraph
{
	/** @brief The graph layout of a layout images rest in, or nothing for one the graph has no equivalent of. */
	std::optional<rhi::ResourceLayout> HomeLayoutOf(VkImageLayout a_layout);
	/** @brief HomeLayoutOf's inverse: the Vulkan layout an image with the home state a_home rests in between graph executions. */
	VkImageLayout RestingLayoutOf(rhi::ResourceLayout a_home);

	/** @brief Wraps an image for BasicRHI in its resting layout. Null when the layout has no equivalent or the import fails. */
	rhi::ResourcePtr ImportRawImage(rhi::Device a_device, const NativeImageInfo& a_image, const char* a_name);

	/** @brief D3D12 only. A BasicRHI resource over the ID3D12Resource a description carries. Null on failure. */
	rhi::ResourcePtr ImportD3D12Resource(rhi::Device a_device, void* a_resource, const char* a_name);

	/** @brief Imports an image as a graph texture whose home state is its resting layout. Sets a_desc.initialLayout. Registers it in
	*  ImageRegistry as an import, so a second live graph resource of the image is fatal. The caller retires it (ImageRegistry::Retire) before the image can go. */
	std::shared_ptr<org::ExternalTextureResource> ImportGraphTexture(rhi::Device a_device, const NativeImageInfo& a_image,
		org::TextureDescription a_desc, const char* a_name);

	/** @brief A shader ref to a_bytes at a_offset of a native buffer, whose import is shared. a_keep holds the import while the ref is in use.
	*  a_address, the device address the ref starts at, tells a reused handle from the buffer imported before; 0 when unknown. */
	BufferRef ImportBufferRef(rhi::Device a_device, std::uint64_t a_buffer, std::uint64_t a_offset, std::uint64_t a_bytes, std::uint64_t a_address,
		std::shared_ptr<const void>& a_keep, std::source_location a_where = std::source_location::current());
}
