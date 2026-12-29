#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>
#include <string_view>

#include "Features/TerrainShadows.h"

namespace DirectX
{
	struct Image;
}

/**
* @brief Terrain Shadows' shadow update as an EarlyPrepass pass.
*
* The feature decides the stripes and their constants, and this class only runs them. Each heightmap is a new value of the HeightMap
* frame variable (its id and size), on which the shadow height map and the client are declared, so both switch in with one frame
* revision. Until a full refresh has run in a graph holding the new client, NeedsRefresh stays true and the feature keeps terrain
* shadows off, so nothing reads unwritten contents.
* Any failure is fatal. Render thread.
*/
class TerrainShadowsPasses : public RenderGraph::Port<TerrainShadowsPasses>
{
public:
	static constexpr std::string_view kName = "Terrain Shadows";

	/** @brief Draws read it at t60. */
	static constexpr std::string_view kShadowHeightId = "TerrainShadows::ShadowHeight";

	/** @brief At SetupResources, with or without an installed heightmap. */
	void Setup();

	/**
	* @brief Stages a new heightmap, which switches in with a later frame revision.
	* @param a_image Mip 0 of the DDS, copied before this returns.
	* @return False before Setup, or, logged, for a heightmap it cannot take.
	*/
	bool SetHeightmap(const DirectX::Image& a_image);

	/** @brief Queues this frame's dispatches. Entries beyond a full refresh are dropped. Only with HasHeightmap. */
	void Submit(std::span<const TerrainShadows::ShadowUpdateCB> a_dispatches, std::uint32_t a_groups, bool a_refresh);

	/** @brief True from SetHeightmap until a full refresh ran in a graph holding that heightmap's client. */
	bool NeedsRefresh() const;

	/**
	* @brief At EarlyPrepass, before Submit. Whether this frame must submit a full refresh: NeedsRefresh, or the stage that held the last
	* one was dropped.
	*/
	bool RefreshDue() const;

	/** @brief Whether a heightmap was set, so kShadowHeightId is that heightmap's from the revision that carries it on. */
	bool HasHeightmap() const;
	~TerrainShadowsPasses();

	struct Impl;
	struct Heightmap;

private:
	friend class RenderGraph::Port<TerrainShadowsPasses>;
	TerrainShadowsPasses();

	std::shared_ptr<Impl> impl;
};
