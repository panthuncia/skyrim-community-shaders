#pragma once

#include <cstdint>
#include <string_view>

namespace SceneRenderer::Api
{
	class CommitContext;

	enum class CommitKind : std::uint8_t
	{
		Depth,   // main depth epoch, whose graph also runs the next frame's state passes
		Colour,  // main colour epoch
		Shadow,  // the shadow epoch's shared inputs
	};

	/** @brief Writes a feature's part of a commit's frame data. Render thread, after the vertex stream uploads and before any pass runs. */
	struct CommitHook
	{
		std::string_view name;
		void (*commit)(const CommitContext& a_commit) = nullptr;
	};

	/** @brief A float4 in Core's feature rows of PS b13, from c17 up to Extensions::kFrameConstantRowsEnd, sampled in each main commit. */
	struct FrameConstantRow
	{
		std::string_view name;
		std::uint32_t row = ~0u;
		void (*sample)(float (&a_out)[4]) = nullptr;
	};
}
