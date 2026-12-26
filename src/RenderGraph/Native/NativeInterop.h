#pragma once

// The native device's resources and device, as the Vulkan handles behind them. On D3D12 the same descriptions carry D3D12 objects:
// an ID3D12Resource where the VkImage or VkBuffer goes.
//
// Vulkan headers are only included when none are visible, so volk-based translation units can include this after
// rhi_interop_vulkan.h.

#include <cstdint>

#ifndef VK_VERSION_1_0
#	include <vulkan/vulkan.h>
#endif

/** @brief The native Vulkan device, for profilers and vendor SDKs (Native::DescribeVulkanDevice). */
struct NativeVulkanDeviceInfo
{
	PFN_vkGetInstanceProcAddr getInstanceProcAddr;
	VkInstance instance;
	std::uint32_t instanceApiVersion;
	VkPhysicalDevice physicalDevice;
	VkDevice device;
	VkQueue graphicsQueue;
	std::uint32_t graphicsQueueFamily;
};

enum class NativeResourceKind : std::uint32_t
{
	None,
	Buffer,
	Image,
};

struct NativeBufferInfo
{
	VkBuffer buffer;  // a D3D11 buffer can be a range of a shared one
	VkDeviceSize offset;
	VkDeviceSize size;
	VkDeviceAddress address;  // of the range's first byte
	VkBufferUsageFlags usage;
};

struct NativeImageInfo
{
	VkImage image;
	VkImageType type;
	VkFormat format;
	VkImageCreateFlags flags;
	VkExtent3D extent;
	std::uint32_t mipLevels;
	std::uint32_t arrayLayers;
	VkSampleCountFlagBits samples;
	VkImageUsageFlags usage;
	VkImageLayout layout;      // the layout the image rests in between uses
	VkImageViewType viewType;  // the SRV's view, or the whole image for a texture
	VkFormat viewFormat;
	VkComponentMapping components;
	VkImageSubresourceRange subresourceRange;
};

/** @brief What is behind a D3D11 buffer, texture or SRV of the native device (Native::DescribeResource). */
struct NativeResourceInfo
{
	NativeResourceKind kind;
	NativeBufferInfo buffer;
	NativeImageInfo image;
};

/** @brief An image to put under a D3D11 texture (Native::WrapTexture): the D3D11 description, then the image and what it was made with. */
struct NativeTextureWrap
{
	std::uint32_t dimension;  // D3D11_RESOURCE_DIMENSION_TEXTURE2D or _TEXTURE3D
	std::uint32_t width;
	std::uint32_t height;
	std::uint32_t depthOrArraySize;  // the depth of a 3D texture, the array size of a 2D one (six per cube)
	std::uint32_t mipLevels;
	std::uint32_t format;  // a typed DXGI_FORMAT: views of another format need VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT on the image
	std::uint32_t sampleCount;
	std::uint32_t bindFlags;  // D3D11_BIND_*
	std::uint32_t miscFlags;  // only D3D11_RESOURCE_MISC_TEXTURECUBE
	VkImage image;
	VkFormat imageFormat;  // the image's format, create flags and usage, exactly as created
	VkImageCreateFlags imageFlags;
	VkImageUsageFlags imageUsage;
};
