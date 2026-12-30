#pragma once

#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <optional>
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
* DCLF draws near terrain a second time, into the terrain depth, without the depth offset. One compute pass at DepthDone writes
* min(main, terrain) as R32 and R16 blended depths, and copies the main depth into the mask. The blended depths are exported,
* because the depth table names them.
* Any failure is fatal. Render thread throughout.
*/
class TerrainBlendingPasses : public RenderGraph::Port<TerrainBlendingPasses>
{
public:
	static constexpr std::string_view kName = "Terrain Blending";

	static constexpr std::string_view kBlendedDepthId = "TerrainBlending::BlendedDepth";
	static constexpr std::string_view kBlendedDepth16Id = "TerrainBlending::BlendedDepth16";
	static constexpr std::string_view kMaskId = "TerrainBlending::Mask";
	static constexpr std::string_view kTerrainDepthId = "TerrainBlending::TerrainDepth";

	/** @brief At SetupResources, with the main depth's description. */
	void Setup(const D3D11_TEXTURE2D_DESC& a_mainDepth);
	/** @brief The terrain depth's slot. Empty before Setup. */
	FrameAnchors::Texture TerrainDepthGraph() const;

	/**
	* @brief Every depth pass: whether objects fade into the ground through the terrain pages, which leaves the depth blend idle.
	* Returns what the adopted revision has, so the blend and its readers switch in one frame.
	*/
	static bool AdoptPages(bool a_active);

	/** @brief What a declaration that asks BlendsDepthIn depends on, besides Terrain Blending's Enabled. */
	static RenderGraph::Frame::Vars::Var<std::optional<bool>> PagesVar();

	/** @brief Whether a_in's revision writes the blended depth. A reader takes the engine's depth otherwise, since the blended one keeps an old frame. */
	static bool BlendsDepthIn(const RenderGraph::Frame::Inputs& a_in);

	/** @brief Every frame, before the depth table names a depth. a_blends: the frame blends, though one whose stage lags blends nothing. */
	void BeforeDepth(bool a_blends);

	/** @brief After the z-prepass. */
	void Blend();

	/** @brief The blended depth's exported view, or null (Holds). */
	ID3D11ShaderResourceView* BlendedDepthSRV(bool a_16bit) const;

	/** @brief Whether the graph holds this frame's blend. The views and the mask's readers follow it. */
	bool Holds() const;
	~TerrainBlendingPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<TerrainBlendingPasses>;
	TerrainBlendingPasses();

	enum class FrameBlend : std::uint8_t
	{
		None,
		Planned,  // the depth table names the graph's exports
		Done,     // the anchor's place has passed. A lagging stage ran nothing, and the blended depth keeps the last frame's
	};

	std::shared_ptr<Impl> impl;
	FrameBlend frame = FrameBlend::None;
};
