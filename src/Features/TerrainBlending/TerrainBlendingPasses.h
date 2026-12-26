#pragma once

#include "RenderGraph/Port.h"
#include "Utils/Setting.h"

#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <string_view>

namespace FrameAnchors
{
	class Texture;
}
namespace RenderGraph::Frame
{
	class Inputs;
}

/**
* @brief Terrain Blending's depth blend on the render graph.
*
* The terrain depth is a persistent, published depth texture. DCLF draws near terrain into it a second time without the depth
* offset. Its clear runs at EarlyPrepass.
* One compute pass at DepthDone writes min(main, terrain) as R32 and R16 blended depths, and copies the main depth into the mask.
* The blended depths are exported, because the depth table names them, and all are published for graph readers.
* All four textures are declared on the world's size and the clients on Enabled (Frame/Declare.h), so a resize or a toggle
* switches in with a frame revision.
* Any failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class TerrainBlendingPasses : public RenderGraph::Port<TerrainBlendingPasses>
{
public:
	static constexpr std::string_view kName = "Terrain Blending";

	/** @brief The published ids. */
	static constexpr std::string_view kBlendedDepthId = "TerrainBlending::BlendedDepth";
	static constexpr std::string_view kBlendedDepth16Id = "TerrainBlending::BlendedDepth16";
	static constexpr std::string_view kMaskId = "TerrainBlending::Mask";
	static constexpr std::string_view kTerrainDepthId = "TerrainBlending::TerrainDepth";

	/** @brief Call at SetupResources, after MakeTerrainDepth. A failure is fatal. */
	void Setup();
	/**
	* @brief Call before Setup, with the main depth's description. The texture lives as long as the game, and its size follows the main
	* depth's. A failure is fatal.
	*/
	void MakeTerrainDepth(const D3D11_TEXTURE2D_DESC& a_desc);
	/** @brief The terrain depth's slot. Empty before MakeTerrainDepth. */
	FrameAnchors::Texture TerrainDepthGraph() const;

	/**
	* @brief At every depth pass, while the depth table holds the engine's own views. Once the main and the terrain depth both
	* exist, the next revision registers the blend's client for them.
	*/
	void Observe();

	/** @brief At setup's build point (Frame::Revision::OnSetupBuildPoint): Observe, when both depths exist, so the setup build holds the blend. */
	void ObserveAtSetup();

	/**
	* @brief Every depth pass: whether objects fade into the ground through the terrain pages, which leaves the depth blend idle.
	* @return What the adopted revision has, so the blend and its readers switch in one frame.
	*/
	static bool AdoptPages(bool a_active);

	/** @brief What a declaration that asks BlendsDepthIn depends on, besides Terrain Blending's Enabled. */
	static const CS::Setting<std::uint64_t>& PagesVar();

	/** @brief Whether a_in's revision writes the blended depth. A reader takes the engine's depth otherwise, since the blended one keeps an old frame. */
	static bool BlendsDepthIn(const RenderGraph::Frame::Inputs& a_in);

	/** @brief Call every frame before the depth table names a depth. a_blends: the frame blends, though one whose stage lags blends nothing. */
	void BeforeDepth(bool a_blends);

	/** @brief After the z-prepass. A failed run is fatal. */
	void Blend();

	/** @brief The blended depth's exported view. Null when the graph does not hold this frame's blend. */
	ID3D11ShaderResourceView* BlendedDepthSRV(bool a_16bit) const;

	/** @brief The one decision the views and the mask's readers follow. Every blending frame holds it. */
	bool Holds() const;
	~TerrainBlendingPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<TerrainBlendingPasses>;
	TerrainBlendingPasses();

	/** @brief Set by BeforeDepth, then by Blend. */
	enum class FrameBlend : std::uint8_t
	{
		None,     // no blend
		Planned,  // the depth table names the graph's exports, the anchor has not run yet
		Written,
		Missed,  // the stage lagged and the anchor ran nothing: the blended depth keeps the last frame's
	};

	std::shared_ptr<Impl> impl;
	FrameBlend frame = FrameBlend::None;
};
