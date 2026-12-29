
#include "RenderGraph/ShaderBindings.h"

#include "EnginePorts/Pipeline/StateConversion.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/LatchBlock.h>
#include <Render/RenderGraph/RenderGraph.h>
#include <Render/Runtime/DescriptorServiceAccess.h>
#include <Render/Runtime/IDescriptorService.h>

#include <exception>
#include <memory>

namespace ShaderBindings
{
	namespace
	{
		/** @brief The active service inside a graph callback, else the runtime's, which exists before any graph is built. Null without a host. */
		org::runtime::IDescriptorService* Service(std::shared_ptr<org::runtime::IDescriptorService>& a_retained)
		{
			if (auto* service = org::runtime::GetActiveDescriptorService())
				return service;
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host)
				return nullptr;
			if (org::host::Graph(*host))
				a_retained = org::host::Graph(*host)->RetainDescriptorService();
			if (!a_retained)
				a_retained = org::host::GetRuntime(*host).Descriptors();
			return a_retained.get();
		}
	}

	org::OwnedDescriptorBinding TryCreateSampler(const rhi::SamplerDesc& a_desc, std::string& a_why)
	{
		std::shared_ptr<org::runtime::IDescriptorService> retained;
		auto* service = Service(retained);
		if (!service)
			RenderGraph::Fatal("shader bindings", "a sampler was asked for without a descriptor service (the graph host does not run)");
		try {
			auto binding = service->SharedSampler(RenderGraphRuntime::Get().DeviceOwner(), a_desc);
			if (!binding)
				a_why = "the backend could not create a sampler";
			return binding;
		} catch (const std::exception& e) {
			a_why = fmt::format("the backend could not create a sampler: {}", e.what());
			return {};
		}
	}

	org::OwnedDescriptorBinding CreateSampler(const rhi::SamplerDesc& a_desc)
	{
		std::string why;
		auto binding = TryCreateSampler(a_desc, why);
		if (!binding)
			RenderGraph::Fatal("shader bindings", why);
		return binding;
	}

	org::OwnedDescriptorBinding CreateSamplerFromD3D11(const D3D11_SAMPLER_DESC& a_desc)
	{
		return CreateSampler(RenderGraph::Engine::Pipeline::SamplerFromD3D11(a_desc));
	}

	org::OwnedDescriptorBinding CreateShaderResourceView(rhi::Resource a_resource, std::shared_ptr<const void> a_owner, const rhi::SrvDesc& a_desc)
	{
		std::shared_ptr<org::runtime::IDescriptorService> retained;
		auto* service = Service(retained);
		if (!service)
			RenderGraph::Fatal("shader bindings", "a shader resource view was asked for without a descriptor service (the graph host does not run)");
		try {
			auto binding = service->CreateOwnedShaderResourceView(RenderGraphRuntime::Get().DeviceOwner(), a_resource, std::move(a_owner), a_desc);
			if (!binding)
				RenderGraph::Fatal("shader bindings", "the backend could not create a shader resource view");
			return binding;
		} catch (const std::exception& e) {
			RenderGraph::Fatal("shader bindings", fmt::format("the backend could not create a shader resource view: {}", e.what()));
		}
	}
}

namespace RenderGraph
{
	std::shared_ptr<org::LatchBlock> MakeLatch(std::string a_name, std::uint32_t a_bytes)
	{
		try {
			return org::LatchBlock::Create(std::move(a_name), a_bytes);
		} catch (const std::exception& e) {
			Fatal("latch block", e.what());
		}
	}
}
