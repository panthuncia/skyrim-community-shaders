#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <string>
#include <string_view>

namespace FrameAnchors
{
	class Texture;
}

/**
 * @brief The sky's face draws also write their occlusion into 32 layer cubemaps: a layer holds the clouds up to it, and the last layer all of
 * them. A changed last layer is copied into the occlusion cubemap that every reader samples.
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

	/** @brief Empties the last layer in the next ReflectionsPrepass run, before its copy. */
	void QueueClear();

	/** @brief Copies the last layer in the next ReflectionsPrepass run. */
	void QueueOcclusionCopy();

	~CloudShadowsPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<CloudShadowsPasses>;
	CloudShadowsPasses();

	std::shared_ptr<Impl> impl;
};
