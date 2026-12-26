#include "Utils/ShaderReflection.h"

#include <ORGModuleServices/ShaderReflection.h>

#include <algorithm>
#include <cstring>
#include <span>

#include <winrt/base.h>

namespace Util
{
	namespace
	{
		constexpr uint32_t Tag(const char (&a_tag)[5])
		{
			return static_cast<uint32_t>(a_tag[0]) | (static_cast<uint32_t>(a_tag[1]) << 8) | (static_cast<uint32_t>(a_tag[2]) << 16) | (static_cast<uint32_t>(a_tag[3]) << 24);
		}

		// The chunk's bytes in a container, empty if it has none.
		std::span<const std::byte> FindChunk(std::span<const std::byte> a_container, uint32_t a_tag)
		{
			const auto* bytes = a_container.data();
			const size_t size = a_container.size();
			if (size < 32)
				return {};
			uint32_t count = 0;
			std::memcpy(&count, bytes + 28, sizeof(count));
			for (uint32_t i = 0; i < count && 32 + 4 * size_t(i) + 4 <= size; ++i) {
				uint32_t offset = 0, tag = 0, chunkSize = 0;
				std::memcpy(&offset, bytes + 32 + 4 * i, sizeof(offset));
				if (size_t(offset) + 8 > size)
					break;
				std::memcpy(&tag, bytes + offset, sizeof(tag));
				std::memcpy(&chunkSize, bytes + offset + 4, sizeof(chunkSize));
				if (tag == a_tag && size_t(offset) + 8 + chunkSize <= size)
					return { bytes + offset + 8, chunkSize };
			}
			return {};
		}

		bool ReflectDxbc(ID3DBlob& a_blob, ShaderReflection& a_reflection)
		{
			winrt::com_ptr<ID3D11ShaderReflection> reflector;
			if (FAILED(D3DReflect(a_blob.GetBufferPointer(), a_blob.GetBufferSize(), IID_PPV_ARGS(reflector.put()))))
				return false;
			D3D11_SHADER_DESC desc;
			if (FAILED(reflector->GetDesc(&desc)))
				return false;
			for (UINT i = 0; i < desc.InputParameters; ++i) {
				D3D11_SIGNATURE_PARAMETER_DESC input;
				if (SUCCEEDED(reflector->GetInputParameterDesc(i, &input)))
					a_reflection.inputs.push_back({ input.SemanticName, input.SemanticIndex });
			}
			for (UINT b = 0; b < desc.ConstantBuffers; ++b) {
				auto* buffer = reflector->GetConstantBufferByIndex(b);
				D3D11_SHADER_BUFFER_DESC bufferDesc;
				if (!buffer || FAILED(buffer->GetDesc(&bufferDesc)))
					continue;
				auto& reflected = a_reflection.buffers.emplace_back();
				reflected.name = bufferDesc.Name;
				reflected.size = bufferDesc.Size;
				for (UINT v = 0; v < bufferDesc.Variables; ++v) {
					auto* variable = buffer->GetVariableByIndex(v);
					D3D11_SHADER_VARIABLE_DESC variableDesc;
					if (FAILED(variable->GetDesc(&variableDesc)))
						continue;
					D3D11_SHADER_TYPE_DESC typeDesc{};
					variable->GetType()->GetDesc(&typeDesc);
					reflected.variables.push_back({ variableDesc.Name, variableDesc.StartOffset, variableDesc.Size, typeDesc.Elements });
				}
			}
			return true;
		}
	}

	const ShaderReflection::Buffer* ShaderReflection::FindBuffer(std::string_view a_name) const
	{
		const auto found = std::ranges::find_if(buffers, [&](const Buffer& a_buffer) { return a_buffer.name == a_name; });
		return found != buffers.end() ? &*found : nullptr;
	}

	bool ReflectShader(ID3DBlob& a_blob, ShaderReflection& a_reflection)
	{
		const std::span bytes(static_cast<const std::byte*>(a_blob.GetBufferPointer()), a_blob.GetBufferSize());
		// D3DReflect cannot read DXC's DXIL container (the D3D12 backend's binaries). It is read through the loaded dxcompiler.dll.
		if (FindChunk(bytes, Tag("DXIL")).empty())
			return ReflectDxbc(a_blob, a_reflection);

		org::services::ShaderReflection dxil;
		if (!org::services::ReflectDxil(bytes, dxil))
			return false;
		for (auto& input : dxil.inputs)
			a_reflection.inputs.push_back({ std::move(input.semantic), input.semanticIndex });
		for (auto& buffer : dxil.constantBuffers) {
			auto& reflected = a_reflection.buffers.emplace_back();
			reflected.name = std::move(buffer.name);
			reflected.size = buffer.size;
			for (auto& member : buffer.members)
				reflected.variables.push_back({ std::move(member.name), member.offset, member.size, member.elements });
		}
		return true;
	}
}
