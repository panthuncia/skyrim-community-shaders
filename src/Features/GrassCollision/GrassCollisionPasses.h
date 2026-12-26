#pragma once

#include "RenderGraph/Port.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

/**
* @brief Grass Collision's update as render-graph passes at EarlyPrepass.
*
* A copy moves the frame's colliders from the latch into graph buffers, then the update writes the 512x512 collision texture.
* The texture is History, since each update reads the last frame's. It is published for DCLF's grass draws and cull.
* EarlyPrepass runs after Main::Update queued the colliders and before every main-view grass draw.
* A setup failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class GrassCollisionPasses : public RenderGraph::Port<GrassCollisionPasses>
{
public:
	static constexpr std::string_view kName = "Grass Collision";

	/** @brief The colliders' limits and strides. */
	struct Limits
	{
		std::uint32_t perFrameBytes = 0;
		std::uint32_t maxBoxes = 0;
		std::uint32_t boxStride = 0;
		std::uint32_t maxInstances = 0;
		std::uint32_t instanceStride = 0;
	};

	/** @brief Copied by Stage. Nothing is kept by reference. */
	struct Frame
	{
		std::span<const std::byte> perFrame;
		std::span<const std::byte> boxes;
		std::span<const std::byte> instances;  // float4 collision spheres
		bool enabled = true;                   // off clears the texture
	};

	/** @brief At SetupResources. A failure is fatal. */
	void Setup(const Limits& a_limits);

	/**
	* @brief Call before each EarlyPrepass run. Sizes past the limits are cut. Only a frame that staged opens the update,
	* so a frame with no camera updates nothing. A disabled frame leaves no displacement anywhere.
	*/
	void Stage(const Frame& a_frame);

	~GrassCollisionPasses();

private:
	friend class RenderGraph::Port<GrassCollisionPasses>;
	GrassCollisionPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
