// RenderGraphRuntime's resource interop: D3D11 resources described for the graph, and graph resources wrapped as D3D11 ones.
// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraphRuntimeInternal.h"

bool RenderGraphRuntime::DescribeResource(IUnknown* a_object, DxvkOrgInteropResourceInfo& a_info)
{
	return impl && RenderGraph::Engine::Native::DescribeResource(a_object, a_info);
}

bool RenderGraphRuntime::DescribeResources(std::span<IUnknown* const> a_objects, std::span<DxvkOrgInteropResourceInfo> a_infos, std::span<HRESULT> a_results)
{
	if (!impl || a_infos.size() != a_objects.size() || a_results.size() != a_objects.size())
		return false;
	for (std::size_t i = 0; i < a_objects.size(); ++i)
		a_results[i] = RenderGraph::Engine::Native::DescribeResource(a_objects[i], a_infos[i]) ? S_OK : E_INVALIDARG;
	return true;
}

winrt::com_ptr<ID3D11Buffer> RenderGraphRuntime::WrapBuffer(org::Resource& a_buffer, const D3D11_BUFFER_DESC& a_desc)
{
	if (!IsActive())
		return nullptr;
	// The wrap names the native buffer, so the buffer never moves.
	return RenderGraph::Engine::Native::WrapBuffer(RenderGraph::Relocation::PinnedResource(a_buffer), a_desc, a_buffer.GetName().c_str());
}

winrt::com_ptr<ID3D11Resource> RenderGraphRuntime::WrapTexture(const rhi::Resource& a_image, const DxvkOrgInteropTextureWrap& a_wrap,
	DxvkOrgInteropResourceInfo& a_info, const char* a_name, const D3D11_SUBRESOURCE_DATA* a_initialData, RenderGraph::Engine::Native::WrapFlags a_flags)
{
	return IsActive() ? RenderGraph::Engine::Native::WrapTexture(a_image, a_wrap, a_info, a_name, a_initialData, a_flags) : nullptr;
}
