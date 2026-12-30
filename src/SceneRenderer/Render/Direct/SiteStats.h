#pragma once

#include <cstddef>
#include <cstdint>

#include <rhi.h>

/**
 * @brief Diagnostics (CS_DCLF_SITE_STATS=1): pipeline statistics per CPU pipeline site and frame, logged every 300 frames.
 * BasicRHI has no clipper counters, so those are not logged.
 */
namespace SceneRenderer::Direct::SiteStats
{
	bool Enabled();
	/**
	 * @brief The recording thread: begins a_site's query in a_list. a_frame is the frame slot the site draws from.
	 * Returns the query's slot, or ~0u for none.
	 */
	std::uint32_t Begin(rhi::Device a_device, rhi::CommandList& a_list, std::size_t a_site, const void* a_frame);
	/** @brief Ends the query in a_slot and resolves it into the readback buffer. */
	void End(rhi::CommandList& a_list, std::uint32_t a_slot);
	/** @brief Render thread, once a_frame has retired: reads its queries and logs every 300 frames. */
	void Collect(const void* a_frame);
}
