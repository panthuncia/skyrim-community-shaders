#pragma once

#include "RenderGraph/Port.h"

#include <cstddef>
#include <cstdint>
#include <functional>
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

	struct Limits
	{
		std::uint32_t perFrameBytes = 0;
		std::uint32_t maxBoxes = 0;
		std::uint32_t boxStride = 0;
		std::uint32_t maxInstances = 0;
		std::uint32_t instanceStride = 0;
	};

	/** @brief Copied by Stage. */
	struct Frame
	{
		std::span<const std::byte> perFrame;
		std::span<const std::byte> boxes;
		std::span<const std::byte> instances;  // float4 collision spheres
		bool enabled = true;                   // off clears the texture
	};

	/** @brief At SetupResources. */
	void Setup(const Limits& a_limits);

	/** @brief Before each EarlyPrepass run. Cuts sizes past the limits. Without it the run updates nothing. A disabled frame clears the texture. */
	void Stage(const Frame& a_frame);

	~GrassCollisionPasses();

private:
	friend class RenderGraph::Port<GrassCollisionPasses>;
	GrassCollisionPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
