#pragma once

// Core's depth pyramid (HZB), the main view's. It keeps the camera its last build was drawn with, so a cull can test last frame's
// depth with the camera that drew it. The gpu-occlusion feature switches it on by registering the pyramid's producer
// (Api/DepthPyramid.h).

#include <ORGModuleServices/Passes/HzbPass.h>

#include <array>
#include <memory>
#include <string_view>

namespace org
{
	class Buffer;
	class PixelBuffer;
}

namespace SceneRenderer::Draws
{
	/** @brief The camera a pyramid was last built with. Render thread. */
	struct PyramidHistory
	{
		std::array<float, 16> viewProj{};  // camera-relative, unjittered, as LatchCullCamera takes it
		std::array<float, 3> eye{};
		bool valid = false;  // false until a build has used the camera, and after the texture is made anew
	};

	/** @brief A pyramid Core keeps across frames. Its texture holds history, so it is never aliased. */
	struct DepthPyramid
	{
		std::shared_ptr<org::PixelBuffer> texture;
		std::shared_ptr<org::Buffer> counter;  // SPD's finished groups, a word per layer
		org::services::HzbLayout layout;
		PyramidHistory history;
	};

	/**
	 * @brief A pyramid for a_layout, named a_name, with its counter "<a_name>-counter". The counter starts unzeroed: its first user
	 * zeroes it before the first build. Null without a producer or a size. Render thread or the build executor.
	 */
	std::shared_ptr<DepthPyramid> MakeDepthPyramid(std::string_view a_name, const org::services::HzbLayout& a_layout);
}
