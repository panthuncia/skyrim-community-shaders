#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

namespace SceneRenderer::Api
{
	class DepthPyramidSetup;

	/**
	 * @brief The producer of the depth pyramid (HZB) Core's cull tests against. One contribution only: without it every cull is frustum only.
	 * Core makes the pyramid and its counter. Mip 0 is half the depth's next power of two on each side, so log2 of a screen extent picks a
	 * mip. setup returns the producer's state for its pass (Extensions::DepthPyramidState). It runs on the render thread or, for a new
	 * display size, on the build executor.
	 */
	struct DepthPyramidContribution
	{
		std::string_view resource;         // the main pyramid's graph name
		std::string_view scratchResource;  // its counter's graph name
		std::shared_ptr<const void> (*setup)(const DepthPyramidSetup& a_setup) = nullptr;
	};
}
