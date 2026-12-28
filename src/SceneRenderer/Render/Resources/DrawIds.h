#pragma once

// The main view's IDs: the target the Z-prepass writes grass and foliage into, and the buffers that turn foliage IDs into lit pixels.
// Features include this header directly, so it must stay self-contained.

#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/GraphResources.h"
#include "SceneRenderer/Render/Payload/Versioned.h"

#include <Render/PassBuilders.h>

#include <cstdint>
#include <memory>

namespace SceneRenderer::Draws
{
	class FoliageDemand;

	/**
	 * @brief The foliage visibility path's buffers (FoliageLayout.h). The declared ones exist when the ID target does, and are otherwise one
	 * element each. The versioned ones are the scene's.
	 */
	struct FoliageBuffers
	{
		::RenderGraph::Frame::DeclaredBuffer records;  // a draw's rows and the place of its posed vertices, by its number
		::RenderGraph::Frame::DeclaredBuffer tables;
		::RenderGraph::Frame::DeclaredBuffer pixels;  // the screen's foliage pixels, list by list
		Versioned posed;                              // the posed vertices, in pose groups
		std::shared_ptr<FoliageDemand> demand;        // how many groups `posed` must hold
		Versioned numbers;                            // each object's first number
	};

	/** @brief Render thread, at setup: the ID target. Exteriors only, since an interior's frames draw no IDs. */
	::RenderGraph::Frame::DeclaredTexture2D DeclareDrawIds();

	/** @brief Render thread, at setup: the buffers, or null in a session without the path. */
	std::shared_ptr<const FoliageBuffers> MakeFoliageBuffers(std::uint32_t a_objects);

	/**
	 * @brief Whether this frame has the path's buffers. Every pass of the path asks it, so that they agree. While the graph changes, a
	 * frame can have the exterior's graph without them (HasIdTarget).
	 */
	bool HasFoliageBuffers(const org::PassPrepareContext& a_preparation, const org::DeclaredViewToken& a_records);
}
