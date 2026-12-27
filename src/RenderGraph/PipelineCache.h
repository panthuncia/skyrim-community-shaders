#pragma once

// The render graph device's on-disk pipeline cache, so a pipeline built in one run is not compiled again in the next.
// The saves are ORGModuleServices' PipelineCacheSaver; this names the file, runs the saves on the streaming executor, and counts and
// clears every configuration's files.

#include <cstdint>
#include <memory>
#include <string>

#include <rhi.h>

namespace RenderGraph::PipelineCache
{
	/**
	 * @brief The cache file for a backend, inside the shader store's folder (which a start does not clear). Empty when
	 * CS_ORG_PIPELINE_CACHE=0 turns the cache off.
	 */
	std::string PathFor(rhi::Backend a_backend);

	/** @brief Render thread, once a frame: PipelineCacheSaver::Tick, which saves when pipelines stop coming and logs the cache's state. Starts a Clear asked for. */
	void Tick(const std::shared_ptr<rhi::DevicePtr>& a_device);

	/** @brief Any thread. The next Tick saves without waiting for pipelines to stop coming (PipelineCacheSaver::RequestSave). */
	void RequestSave();

	/** @brief Any thread. Whether a save runs, or one RequestSave asked for has not started (PipelineCacheSaver::SavePending). */
	bool SavePending();

	/**
	 * @brief Any thread. Deletes both backends' cache files, of every device configuration, and empties the open cache, so the next
	 * start builds every pipeline again. Runs on the streaming executor. Files another running game uses stay.
	 */
	void Clear();

	/** @brief How many pipeline cache files there are, for both backends and every device configuration. */
	struct DiskUsage
	{
		std::uint32_t files = 0;
		std::uint64_t bytes = 0;
	};
	/** @brief Reads the cache's folder, so call it away from the frame. */
	DiskUsage MeasureDisk();
}
