#pragma once

#include "RenderGraph/FrameAnchors.h"

#include <cstdint>

namespace RenderGraph::Engine
{
	/** @brief In native mode with CS's post chain these are CS's fixed images. Otherwise they are the engine's targets of the call. */
	struct TonemapTargets
	{
		FrameAnchors::Texture input;
		FrameAnchors::Texture output;
		rhi::Format inputFormat{};     // rhi::Format::Unknown when not known
		rhi::Format outputFormat{};
		bool chain = false;  // the input is also written by a client that changes the scene
	};

	/**
	* @brief CS's work at the HDR effect's place in the end-of-frame effects, in order: the Tonemap anchor, which runs Post
	* Processing's chain, then Effects11, which may replace the effect. Returns whether the caller still draws the HDR effect from
	* a_input into a_output. Render thread.
	*/
	[[nodiscard]] bool TonemapCallSite(std::uint32_t a_input, std::uint32_t a_output);
}
