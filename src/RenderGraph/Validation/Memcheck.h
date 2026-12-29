#pragma once

// Memory write validation (docs/development/render-graph.md). Builds without CS_ORG_MEMCHECK only log that ORG_MEMCHECK does nothing.

#include <cstdint>
#include <string>
#include <string_view>

#include <rhi.h>

namespace RenderGraph::Memcheck
{
	/** @brief Installs the layer when ORG_MEMCHECK asks for it. Right after the device is made, before anything copies it. */
	void Install(rhi::Device& a_device);

	/** @brief Logs that the layer does not support a_backend yet. */
	void Unsupported(std::string_view a_backend);

	/** @brief The test command org.memcheck=<frames>: content checks for that many presents. */
	bool Arm(std::uint32_t a_frames, std::string& a_error);

	/** @brief a_buffer is a feedback buffer (UndeclaredAccess::NoteHostFeedback's contract). Any thread. */
	void DeclareFeedback(const rhi::ResourceHandle& a_buffer);

	/** @brief a_resource is outside the graph and only pass a_pass uses it, starting its contents each time. Any thread. */
	void DeclareOwner(const rhi::ResourceHandle& a_resource, const char* a_pass);
}
