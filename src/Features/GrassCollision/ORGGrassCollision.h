#pragma once

#include "RenderGraph/Port.h"

#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

/**
* @brief Grass Collision's update as render-graph passes at EarlyPrepass, in graph mode.
*
* A copy moves the frame's colliders from the latch into graph buffers, then the update writes the 512x512 collision texture.
* The texture is History, since each update reads the last frame's. It is exported for the engine's grass at t100 and published for DCLF.
* EarlyPrepass runs after Main::Update queued the colliders and before every main-view grass draw.
* In graph mode a setup failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class ORGGrassCollision : public RenderGraph::Port<ORGGrassCollision>
{
public:
	static constexpr std::string_view kName = "Grass Collision";

	/** @brief The D3D11 path's limits and strides. */
	struct Limits
	{
		std::uint32_t perFrameBytes = 0;
		std::uint32_t maxBoxes = 0;
		std::uint32_t boxStride = 0;
		std::uint32_t maxInstances = 0;
		std::uint32_t instanceStride = 0;
		D3D11_TEXTURE2D_DESC texture{};    // SRV and UAV
	};

	/** @brief Copied by Stage. Nothing is kept by reference. */
	struct Frame
	{
		std::span<const std::byte> perFrame;
		std::span<const std::byte> boxes;
		std::span<const std::byte> instances;  // float4 collision spheres
		bool enabled = true;                   // off clears the texture, as the D3D11 path does
	};

	/**
	* @brief At SetupResources. In graph mode a failure is fatal.
	* @return True when the update runs on the graph. False outside graph mode, where Grass Collision uses D3D11.
	*/
	bool Setup(const Limits& a_limits);

	/**
	* @brief Call before each EarlyPrepass run. Sizes past the limits are cut. Only a frame that staged opens the update,
	* so a frame with no camera updates nothing. A disabled frame leaves no displacement anywhere.
	*/
	void Stage(const Frame& a_frame);

	/** @brief Null when inactive. */
	ID3D11ShaderResourceView* CollisionSRV() const;
	/** @brief The mask of tiles where grass can be displaced. Null when inactive. */
	ID3D11ShaderResourceView* TileMaskSRV() const;
	~ORGGrassCollision();

private:
	friend class RenderGraph::Port<ORGGrassCollision>;
	ORGGrassCollision();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
