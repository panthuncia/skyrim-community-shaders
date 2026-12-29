#pragma once

// Without a contribution there is no pyramid, and culling is frustum only.

#include "SceneRenderer/Api/DepthPyramid.h"
#include "SceneRenderer/Api/Passes.h"

#include <rhi.h>

#include <cstdint>
#include <memory>
#include <string>

namespace SceneRenderer::Api
{
	class DepthPyramidSetup
	{
	public:
		rhi::Device device;
		std::uint32_t width = 0, height = 0;  // of the main view
	};
}

namespace SceneRenderer::Extensions
{
	struct DepthPyramidEntry
	{
		std::string resource, scratchResource;
		decltype(Api::DepthPyramidContribution::setup) setup = nullptr;
	};

	void ResolveDepthPyramid(const Api::DepthPyramidContribution& a_registered);
	// Null without a contribution.
	const DepthPyramidEntry* DepthPyramidOf();
	// Render thread or the build executor, per main resource set. Null without a contribution.
	std::shared_ptr<const void> SetUpDepthPyramid(rhi::Device a_device, std::uint32_t a_width, std::uint32_t a_height);
	// Render thread, at graph build. The state setup made for a_context's main resources.
	const std::shared_ptr<const void>& DepthPyramidState(const Api::PassContext& a_context);
	template <class T>
	std::shared_ptr<const T> DepthPyramidState(const Api::PassContext& a_context)
	{
		return std::static_pointer_cast<const T>(DepthPyramidState(a_context));
	}
}
