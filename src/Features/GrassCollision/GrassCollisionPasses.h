#pragma once

#include "Features/GrassCollision.h"
#include "RenderGraph/Port.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

/**
 * @brief Grass Collision's update at EarlyPrepass, before every main-view grass draw. A copy moves the frame's colliders into graph buffers,
 * then the update writes the 512x512 collision texture from the last frame's. A setup failure is fatal. Render thread.
 */
class GrassCollisionPasses : public RenderGraph::Port<GrassCollisionPasses>
{
public:
	static constexpr std::string_view kName = "Grass Collision";

	/** @brief At SetupResources, with the most boxes and shapes a frame stages. */
	void Setup(std::uint32_t a_maxBoxes, std::uint32_t a_maxShapes);

	/** @brief Before each EarlyPrepass run, which updates nothing without it. Off clears the texture. */
	void Stage(const GrassCollision::PerFrame& a_perFrame, std::span<const GrassCollision::BoundingBoxPacked> a_boxes, std::span<const float4> a_shapes, bool a_on);

	~GrassCollisionPasses();

private:
	friend class RenderGraph::Port<GrassCollisionPasses>;
	GrassCollisionPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
