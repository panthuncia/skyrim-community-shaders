#pragma once

#include <d3dcompiler.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Util
{
	/** @brief A shader's inputs and constant buffers, from D3DReflect or from DXC's DXIL. */
	struct ShaderReflection
	{
		struct Variable
		{
			std::string name;
			uint32_t offset = 0;
			uint32_t size = 0;
			uint32_t elements = 0;
		};
		struct Buffer
		{
			std::string name;
			uint32_t size = 0;
			std::vector<Variable> variables;
		};
		struct Input
		{
			std::string semantic;
			uint32_t index = 0;
		};
		std::vector<Input> inputs;
		std::vector<Buffer> buffers;

		const Buffer* FindBuffer(std::string_view a_name) const;
	};

	/** @brief Reflects a shader blob of either compiler. False if it could not be read. */
	bool ReflectShader(ID3DBlob& a_blob, ShaderReflection& a_reflection);
}
