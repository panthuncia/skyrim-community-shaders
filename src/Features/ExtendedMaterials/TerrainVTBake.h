#pragma once

#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LandCell.h"
#include "TerrainVT.h"

struct LandscapeSeamsDrawn;

/**
 * @brief Picks the RVT pages to bake: LOD land layers as background (TerrainVTPasses), then the loaded land Drawcall Limit Fix draws
 * from above with EM_VT_BAKE variants. Fine pages wait until every loaded quad under them draws.
 */
class TerrainVTBake
{
public:
	/// Pages up to this mip are held back while a loaded quad they cover, and the game does not hide, has no draw; coarser ones
	/// show and bake again once every such quad has one.
	static constexpr uint32_t kStrictMips = 7;
	/// Terrain quad side, world units: a cell is two quads wide.
	static constexpr double kQuadUnits = 2048.0;
	static constexpr double kCellUnits = 4096.0;

	/// A loaded land quad Drawcall Limit Fix draws: its centre, and a version that moves with its material or its objects.
	struct GraphQuad
	{
		float x;
		float y;
		uint64_t version;
	};

	/**
	 * @brief This frame's pages, whose LOD land TerrainVTPasses draws and whose loaded land Drawcall Limit Fix draws. A fine page waits
	 * until every loaded quad under it that the game does not hide draws, by the quads of the last SetGraphQuads.
	 * @param landCells LandCells() of the frame's snapshot.
	 * @param contentKey Anything that changes what a page holds (blend settings); a change evicts every page.
	 */
	std::vector<TerrainVT::Page> TakeGraphPages(TerrainVT& terrainVT, const std::vector<LandCell>& landCells, uint64_t contentKey);

	/**
	 * @brief The loaded quads the installed land draws hold, once they moved. A quad that came or went, or whose version changed, as
	 * when a finer texture mip arrived, marks the pages over it stale.
	 */
	void SetGraphQuads(TerrainVT& terrainVT, const std::vector<GraphQuad>& a_quads);

	/** @brief The seams the land draws have. A quad whose seams came, changed or went marks the pages over it stale. An older list than the last is ignored. */
	void SetSeams(TerrainVT& terrainVT, const std::shared_ptr<const LandscapeSeamsDrawn>& a_seams);

	/** @brief Whether a drawn quad reaches into the page's tile, border included. */
	bool GraphQuadsUnder(const TerrainVT::Page& page) const;

	/** @brief What a page of TakeGraphPages can be finished as. */
	enum class GraphBake
	{
		Complete,    // every loaded quad under it is in the bake
		Incomplete,  // some are missing, but a coarse page shows until it bakes again
		Wait,        // it stays requested
	};

	/** @brief What `page` holds. a_landDrawn says whether the frame's land draws ran. */
	GraphBake GraphBakeOf(TerrainVT& terrainVT, const TerrainVT::Page& page, bool a_landDrawn) const;

	/** @brief The cells of the TES grid that are attached and have land, or that hide some of it. Game state, read at the capture point. */
	static std::vector<LandCell> LandCells();

private:
	/** @brief Evicts the pages over land cells that were loaded or unloaded, or hide other quads, since the last call; a_cells are the grid's now. */
	void TrackLoadedCells(TerrainVT& terrainVT, const std::vector<LandCell>& a_cells);

	/** @brief Quads (CellKey of quad indices) and their versions. */
	using QuadVersions = std::unordered_map<uint32_t, uint64_t>;
	/** @brief Marks the pages over each quad stale that a_now and a_before do not hold at the same version. */
	static void MarkChanged(TerrainVT& terrainVT, const QuadVersions& a_before, const QuadVersions& a_now);

	/** @brief False when a loaded quad that the game does not hide lies under the page and has no draw (`drawnQuads`, CellKey of quad indices). */
	bool PassesCoverPage(const TerrainVT::Page& page, const std::unordered_set<uint32_t>& drawnQuads) const;

	static uint32_t CellKey(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); }

	/// Absolute cells of the TES grid that are attached and have land, with the quads they hide (LandCell::hiddenQuads).
	std::unordered_map<uint32_t, uint8_t> loadedCells;
	uint64_t bakedContentKey = 0;

	/// The drawn quads.
	QuadVersions graphQuads;
	std::unordered_set<uint32_t> graphQuadKeys;
	/// The quads with seams, and their list's serial.
	QuadVersions seamQuads;
	uint64_t seamSerial = 0;
};
