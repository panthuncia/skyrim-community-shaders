#pragma once

#include <Render/OwnedDescriptorBinding.h>
#include <Render/ShaderBindings.h>
#include <rhi.h>

#include <memory>

/**
 * @brief The C++ side of dual-target shaders (package/Shaders/Common/OrgResources.hlsli). A pass mirrors the shader's push block in a
 * struct of handles, in the shader's list order, and pushes it at record time:
 *
 *     struct DiffuseIBLBlock { ShaderBindings::Handle envTexture, iblTexture, linearSampler; };
 *     program = ComputeProgram::Load(device, { .source = "IBL/DiffuseIBLCS.hlsl", .constantWords = ShaderBindings::Words<DiffuseIBLBlock>() });
 *     DiffuseIBLBlock block{ a_recording.Index(env), a_recording.Index(ibl), sampler.Index() };
 *     program->Dispatch(a_recording, ShaderBindings::Data(block), 1, 1, 1);
 *
 * Per-frame values go in a LATCH entry, so that the recording does not depend on them.
 */
namespace ShaderBindings
{
	using org::shader_bindings::kMaxPushWords;
	using Handle = org::shader_bindings::Handle;
	using org::shader_bindings::Words;
	using Latch = org::shader_bindings::Latch;
	using org::shader_bindings::ConstantsOf;
	using org::shader_bindings::Data;
	using org::shader_bindings::LatchOf;
	using SamplerPreset = org::shader_bindings::SamplerPreset;
	using org::shader_bindings::SamplerDescOf;

	/** @brief Render thread, with the runtime active. Fatal when the backend cannot make it. */
	org::OwnedDescriptorBinding CreateSampler(const rhi::SamplerDesc& a_desc);

	/** @brief For a description that is not ours, such as a preset's: empty on failure, with a_why. */
	org::OwnedDescriptorBinding TryCreateSampler(const rhi::SamplerDesc& a_desc, std::string& a_why);

	/** @brief Fatal for an enum that is not a D3D11 value. */
	rhi::SamplerDesc SamplerFromD3D11(const D3D11_SAMPLER_DESC& a_desc);

	inline org::OwnedDescriptorBinding CreateSamplerFromD3D11(const D3D11_SAMPLER_DESC& a_desc) { return CreateSampler(SamplerFromD3D11(a_desc)); }

	/** @brief The shared sampler for a_preset, made on first use. Render thread or a graph callback. Fatal when the backend cannot make it. */
	org::OwnedDescriptorBinding Sampler(SamplerPreset a_preset);

	/**
	 * @brief For a resource the graph does not track. The caller keeps it in its shader-read layout while a shader may read it. Render thread.
	 * Fatal when the backend cannot make it.
	 */
	org::OwnedDescriptorBinding CreateShaderResourceView(rhi::Resource a_resource, std::shared_ptr<const void> a_owner, const rhi::SrvDesc& a_desc);
}
