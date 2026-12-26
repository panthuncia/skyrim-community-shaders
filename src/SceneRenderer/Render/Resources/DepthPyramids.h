#pragma once

// Core's depth pyramids (HZBs): the main view's and each two-pass view set's. Each keeps, per layer, the camera its last build
// was drawn with, so a cull can test last frame's depth with the camera that drew it.
// The gpu-occlusion feature switches them on by registering the pyramid producer (Api/DepthPyramid.h).

#include <ORGModuleServices/Passes/HzbPass.h>

#include <array>
#include <memory>
#include <string_view>
#include <vector>

namespace org
{
	class Buffer;
	class PixelBuffer;
}

namespace SceneRenderer::Draws
{
	/** @brief The camera a pyramid layer was last built with. Render thread. */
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
		std::vector<PyramidHistory> history;  // per layer
	};

	/** @brief Whether pyramids are made at all: the gpu-occlusion feature registered the producer. Any thread, after install. */
	bool DepthPyramidsEnabled();

	/**
	 * @brief A pyramid for a_layout, named a_name, with its counter "<a_name>-counter". The counter starts unzeroed: its first user
	 * zeroes it before the first build. Null without the producer or a size. Render thread or the build executor.
	 */
	std::shared_ptr<DepthPyramid> MakeDepthPyramid(std::string_view a_name, const org::services::HzbLayout& a_layout);
}
