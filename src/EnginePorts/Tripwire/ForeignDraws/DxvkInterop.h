#pragma once

// The exports of our DXVK build (dxvk_d3d11.dll) that the side device uses. DXVK compiles the same declarations from
// extern/dxvk/src/d3d11/d3d11_org_interop.h: keep the names, layouts and version equal.
//
// volk brings the Vulkan headers: it must be the first of them in every file, whatever order the includes have.

#include <cstdint>
#include <d3d11.h>

#include <volk.h>

#define DXVK_ORG_INTEROP_VERSION 8u

// The start of DXVK's interop interface, which its D3D11 device answers for (extern/dxvk/src/dxgi/dxgi_interfaces.h).
struct __declspec(uuid("e2ef5fa5-dc21-4af7-90c4-f67ef6a09323")) IDXGIVkInteropDevice : IUnknown
{
	virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance* pInstance, VkPhysicalDevice* pPhysDev, VkDevice* pDevice) = 0;
	virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue* pQueue, uint32_t* pQueueFamilyIndex) = 0;
	virtual void STDMETHODCALLTYPE TransitionSurfaceLayout(IUnknown* pSurface, const VkImageSubresourceRange* pSubresources, VkImageLayout OldLayout,
		VkImageLayout NewLayout) = 0;
	// Flushes the immediate context and waits until DXVK's own thread has taken all its commands. Not for the GPU.
	virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
};

extern "C"
{
	struct DxvkOrgInteropBufferInfo
	{
		VkBuffer buffer;
		VkDeviceSize offset;
		VkDeviceSize size;
		VkDeviceAddress address;
		VkBufferUsageFlags usage;
	};

	struct DxvkOrgInteropImageInfo
	{
		VkImage image;
		VkImageType type;
		VkFormat format;
		VkImageCreateFlags flags;
		VkExtent3D extent;
		uint32_t mipLevels;
		uint32_t arrayLayers;
		VkSampleCountFlagBits samples;
		VkImageUsageFlags usage;
		VkImageLayout layout;  // the layout DXVK keeps the image in between its own commands
		VkImageViewType viewType;
		VkFormat viewFormat;
		VkComponentMapping components;
		VkImageSubresourceRange subresourceRange;
	};

	struct DxvkOrgInteropResourceInfo
	{
		uint32_t version;  // DXVK_ORG_INTEROP_VERSION
		uint32_t kind;     // 1: a buffer, 2: an image
		DxvkOrgInteropBufferInfo buffer;
		DxvkOrgInteropImageInfo image;
	};

	// The Vulkan object behind a D3D11 buffer, texture or SRV. DXVK keeps a described image in GENERAL from then on.
	typedef HRESULT(__stdcall* PFN_dxvkGetInteropResourceInfo)(ID3D11Device* pDevice, IUnknown* pObject, DxvkOrgInteropResourceInfo* pInfo);

	// Flushes the immediate context and runs pCallback on DXVK's submission thread, in stream order, with the graphics queue locked.
	typedef void (*PFN_dxvkOrgInteropQueueCallback)(void* user, VkQueue queue);
	typedef HRESULT(__stdcall* PFN_dxvkEnqueueQueueCallback)(ID3D11Device* pDevice, PFN_dxvkOrgInteropQueueCallback pCallback, void* pUser);

	// The client made the instance and the device and keeps them. DXVK submits to the one queue given and calls lockQueue around every access
	// to it. enabledFeatures is the pNext chain the device was made with; DXVK uses only what it enables.
	struct DxvkOrgImportDeviceInfo
	{
		uint32_t version;  // 1
		PFN_vkGetInstanceProcAddr getInstanceProcAddr;
		VkInstance instance;
		uint32_t instanceExtensionCount;
		const char* const* instanceExtensions;
		VkPhysicalDevice physicalDevice;
		VkDevice device;
		VkQueue queue;
		uint32_t queueFamily;
		uint32_t queueIndex;
		uint32_t deviceExtensionCount;
		const char* const* deviceExtensions;
		const VkPhysicalDeviceFeatures2* enabledFeatures;
		void (*lockQueue)(void* user, BOOL lock);
		void* user;
	};
	// A D3D11 device (feature level 11_1 at most) and its immediate context. It has no DXGI adapter.
	typedef HRESULT(__stdcall* PFN_dxvkCreateDeviceOnVkDevice)(const DxvkOrgImportDeviceInfo* pInfo, ID3D11Device** ppDevice,
		ID3D11DeviceContext** ppImmediateContext);
}
