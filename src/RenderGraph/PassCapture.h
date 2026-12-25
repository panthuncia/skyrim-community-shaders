#pragma once

#include <ORGModuleServices/ShaderCompiler.h>

#include <string>

namespace rhi
{
	class Device;
}

namespace RenderGraph::PassCapture
{
	/**
	 * Dumps of one graph pass for offline replay, native D3D12 only. CS_ORG_PASS_CAPTURE names the passes. Each gets a native command list
	 * of its own (rhi::dx12::BeginPassCapture), and once armed its next run with work is dumped: everything its shaders can reach, its
	 * shaders, and what it wrote. The capture stops the frame while it reads the memory back. Unset, or in a build without
	 * BASICRHI_ENABLE_PASS_CAPTURE (CS_GPU_LEDGER), nothing is installed.
	 */

	/** @brief Setup: right after the D3D12 device is made, before any view or pipeline and before the graphs run. */
	void Install(rhi::Device a_device);

	/**
	 * @brief Setup: the shader compiler's inspector. It keeps each DXIL shader's compile request, so that a dump says how to compile its
	 * shaders again, and calls a_next. Without the switch it is a_next itself.
	 */
	org::services::ShaderCompiler::Inspector Inspect(org::services::ShaderCompiler::Inspector a_next);

	/** @brief Any thread: dumps a_passes (names separated by ';', each may end in '*'; empty: the switch's) at their next run. False with a_error set when it cannot. */
	bool Arm(const std::string& a_passes, std::string& a_error);

	/** @brief Whether every pass armed by its full name is dumped and all the files are written. */
	bool Done();
}
