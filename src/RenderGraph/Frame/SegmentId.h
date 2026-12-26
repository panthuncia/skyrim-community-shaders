#pragma once

#include <cstdint>

// The segments alone, for headers that need their count. Keep the often-changing description fields out of this header.

namespace RenderGraph::Frame
{
	/**
	 * @brief The declared frame's segments, in frame order. PreDepth holds the frame's start (cubemap faces, face tint, water effects) and the EarlyPrepass clients. PreMain holds the depth
	 * copy, Terrain Blending, the shadow mask, light culling and the Prepass clients.
	 */
	enum class SegmentId : std::uint8_t
	{
		PreDepth,
		PreMain,
		Deferred,        // deferred passes, composite, water mask, RenderWorld scopes, kMAIN copy, water and the post-water composite
		Sun,             // the precipitation, under water the water, the sun's occlusion query. After DCLF's forward epoch and before the first-person one
		Ui,              // every frame kind: in world frames volumetric lighting through the tonemap first, then the menus, movies and overlay up to just before the present
		Count
	};
	inline constexpr std::uint32_t kSegments = static_cast<std::uint32_t>(SegmentId::Count);

	const char* SegmentName(SegmentId a_segment);
}
