#pragma once

namespace SceneRenderer::Draws
{
	/** @brief Fixed-stride rows in a buffer of the scene's set. A row past the sealed capacity waits for the growth. */
	struct GrowableRows : org::services::GrowableRows
	{
		bool Create(std::uint32_t a_stride, std::uint32_t a_rows, const char* a_name, org::services::GrowthPolicy a_policy = org::services::GrowthPolicy::Doubling(),
			org::services::GrowableContents a_contents = org::services::GrowableContents::Fresh, org::services::GrowableCapture a_capture = {});
	};
}
