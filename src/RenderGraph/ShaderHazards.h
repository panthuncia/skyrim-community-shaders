#pragma once

#include <ORGModuleServices/ShaderCompiler.h>

namespace RenderGraph
{
	/**
	 * @brief Development builds (CS_SHADER_CHECK): the inspector that checks every SPIR-V module, those from the store too, for code that is
	 * risky for a driver's compiler (tools/shader-check). An error is fatal, a warning is logged. The store folder remembers modules
	 * without findings. Runs on the thread of each compile. a_compiler must outlive it.
	 */
	org::services::ShaderCompiler::Inspector MakeShaderHazardCheck(org::services::ShaderCompiler& a_compiler);
}
