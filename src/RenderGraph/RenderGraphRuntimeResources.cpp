// RenderGraphRuntime's resource interop: D3D11 resources described for the graph, and graph resources wrapped as D3D11 ones.

#include "RenderGraphRuntimeInternal.h"

bool RenderGraphRuntime::DescribeResource(IUnknown* a_object, NativeResourceInfo& a_info)
{
	return impl && RenderGraph::Engine::Native::DescribeResource(a_object, a_info);
}

winrt::com_ptr<ID3D11Resource> RenderGraphRuntime::WrapTexture(const rhi::Resource& a_image, const NativeTextureWrap& a_wrap,
	NativeResourceInfo& a_info, const char* a_name, const D3D11_SUBRESOURCE_DATA* a_initialData, RenderGraph::Engine::Native::WrapFlags a_flags)
{
	return IsActive() ? RenderGraph::Engine::Native::WrapTexture(a_image, a_wrap, a_info, a_name, a_initialData, a_flags) : nullptr;
}
