#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace FrameAnchors
{
	class Texture;
}

namespace RenderGraph::Frame
{
	class OneShot;
}

/**
* @brief Cloud Shadows' occlusion copy and layer operations on the render graph.
*
* Each cloud layer drawn into a reflection face also writes its occlusion into one of 32 layer cubemaps. At the first
* reflections prepass of a frame a changed last layer is copied into the occlusion cubemap every reader samples. A copy has no
* indirect form, so this is a gated compute copy and the recording stays the same.
* The clears and copies of layer faces between draws are queued as layer operations and run at the next anchor as a gather
* pass then a scatter pass.
* A setup failure, and any refusal of the occlusion copy or a layer operation, is fatal. Render thread
* throughout. Free of ORG/Vulkan includes.
*/
class CloudShadowsPasses : public RenderGraph::Port<CloudShadowsPasses>
{
public:
	static constexpr std::string_view kName = "Cloud Shadows";

	/** @brief The occlusion cubemap's published id. */
	static constexpr std::string_view kOcclusionId = "CloudShadows::Occlusion";

	/** @brief Every graph user takes a layer through this: one resource serves them all. Null before the layer is made. */
	static FrameAnchors::Texture ImportLayer(int a_layer);

	/** @brief Empty before the layer is made. */
	static std::string PublishedLayerId(int a_layer);

	/**
	* @brief Call at SetupResources. Makes the layers and the occlusion cubemap, R8 cubemaps of the reflection cubemap's shape that live as
	* long as the game, and declares the clients. A failure is fatal.
	*/
	void Setup(const D3D11_TEXTURE2D_DESC& a_reflections);

	/** @brief The next ReflectionsPrepass run copies the last layer into the occlusion cubemap. Fatal before setup. */
	void QueueOcclusionCopy();

	/** @brief The anchor whose next run does the operation. */
	enum class LayerOpPoint : std::uint8_t
	{
		ReflectionsPrepass,
		SkyReflections,
		EarlyPrepass,
	};

	/** @brief Clears face of dst when src == kClearOp, else copies the same face from src. */
	struct LayerOp
	{
		std::uint8_t dst = 0;
		std::uint8_t src = 0;
		std::uint8_t face = 0;
	};
	static constexpr std::uint8_t kClearOp = 0xFF;

	/**
	* @brief Render thread. A refusal is fatal: no setup, an op out of range, another anchor's ops still queued, no scheduled run of the anchor, or a full scratch array.
	*/
	void QueueLayerOp(LayerOpPoint a_point, LayerOp a_op);

	/** @brief The run that takes the queued layer operations does a_shot's work with them. a_shot lives as long as the game. */
	void TakeWithLayerOps(RenderGraph::Frame::OneShot& a_shot);

	~CloudShadowsPasses();

	struct Impl;

	struct LayerOps;

private:
	friend class RenderGraph::Port<CloudShadowsPasses>;
	CloudShadowsPasses();

	/** @brief After Setup made the layers, whose description is a_layer. */
	void SetupLayerOps(const D3D11_TEXTURE2D_DESC& a_layer);

	std::shared_ptr<Impl> impl;
	std::shared_ptr<LayerOps> layerOps;
};
