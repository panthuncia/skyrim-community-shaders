#pragma once

#include <ORGModuleServices/ShaderReflection.h>

#include <cstddef>
#include <span>

namespace SceneRenderer
{
	/** @brief OMS's stage reflection, with DXIL bindings numbered as DCLF's SPIR-V builds shift them. */
	struct SpirvReflection : org::services::ShaderReflection
	{
		/** @brief False if a_module is neither SPIR-V nor DXIL. */
		bool Parse(std::span<const std::byte> a_module);
	};
}
