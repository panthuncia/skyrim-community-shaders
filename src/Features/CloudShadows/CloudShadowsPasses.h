#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace FrameAnchors
{
	class Texture;
	enum class Anchor : std::uint32_t;
}

namespace RenderGraph::Frame
{
	class OneShot;
}

/**
 * @brief Each cloud layer drawn into a reflection face also writes its occlusion into one of 32 layer cubemaps. A changed last layer is
 * copied into the occlusion cubemap that every reader samples. The copy is a compute pass, because a copy has no indirect form.
 * Clears and copies of layer faces are queued, and run at the next anchor as a gather pass, then a scatter pass.
 * Any failure or refusal is fatal. Render thread.
 */
class CloudShadowsPasses : public RenderGraph::Port<CloudShadowsPasses>
{
public:
	static constexpr std::string_view kName = "Cloud Shadows";

	static constexpr std::string_view kOcclusionId = "CloudShadows::Occlusion";

	/** @brief Null before the layer is made. */
	static FrameAnchors::Texture ImportLayer(int a_layer);

	/** @brief Empty before the layer is made. */
	static std::string PublishedLayerId(int a_layer);

	/** @brief Makes cubemaps of the reflection cubemap's shape, which live as long as the game. */
	void Setup(const D3D11_TEXTURE2D_DESC& a_reflections);

	/** @brief Copies the last layer in the next ReflectionsPrepass run. */
	void QueueOcclusionCopy();

	/** @brief Clears the face of dst when src == kClearOp, else copies the same face from src. */
	struct LayerOp
	{
		std::uint8_t dst = 0;
		std::uint8_t src = 0;
		std::uint8_t face = 0;
	};
	static constexpr std::uint8_t kClearOp = 0xFF;

	/** @brief The queue holds one anchor's operations at a time. */
	void QueueLayerOp(FrameAnchors::Anchor a_anchor, LayerOp a_op);

	/** @brief a_shot lives as long as the game. */
	void TakeWithLayerOps(RenderGraph::Frame::OneShot& a_shot);

	~CloudShadowsPasses();

	struct Impl;

	struct LayerOps;

private:
	friend class RenderGraph::Port<CloudShadowsPasses>;
	CloudShadowsPasses();

	void SetupLayerOps(const D3D11_TEXTURE2D_DESC& a_layer);

	std::shared_ptr<Impl> impl;
	std::shared_ptr<LayerOps> layerOps;
};
