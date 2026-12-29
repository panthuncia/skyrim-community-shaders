#include "SceneRenderer/Extensions/DepthPyramid.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Render/Internal.h"

namespace SceneRenderer::Extensions
{
	std::shared_ptr<const void> SetUpDepthPyramid(rhi::Device a_device, std::uint32_t a_width, std::uint32_t a_height)
	{
		const auto* producer = DepthPyramidOf();
		return producer ? producer->setup({ a_device, a_width, a_height }) : nullptr;
	}

	const std::shared_ptr<const void>& DepthPyramidState(const Api::PassContext& a_context) { return a_context.Main()->hzbState; }
}
