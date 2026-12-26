#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "TerrainVTPasses.h"

/**
 * @brief Landscape runtime virtual texture (sampling: ExtendedMaterialsTerrainVT.hlsli): a toroidal page table
 * over a tile pool (BC1, BC3 and BC4), filled from depth feedback under an LRU. This is the residency; TerrainVTPasses holds the GPU side.
 */
class TerrainVT
{
public:
	static constexpr uint32_t kMips = 12;  // EM_VT_MIPS
	static constexpr uint32_t kPageTexels = 128;
	static constexpr uint32_t kBorder = 8;                              // EM_VT_BORDER: absorbs an 8x anisotropic footprint (EM_VT_MAX_ANISO)
	static constexpr uint32_t kTileTexels = kPageTexels + 2 * kBorder;  // 144
	static constexpr uint32_t kTilesX = 64;                             // EM_VT_TILES
	/// The most rows the pool has (TerrainVTPasses::TileRows). A 1440p view of open terrain requests about 3000 pages.
	static constexpr uint32_t kTilesY = 64;
	static constexpr uint32_t kTableSize = 64;
	static constexpr uint32_t kSlices = 4;  // albedo, normal + gloss, RMAOS, height
	/// Mip 0 texel, world units.
	static constexpr double kTexel0 = 0.125;
	/// Bakes per frame: kBakesPerFrame, plus one per kBacklogPerBake pages still queued, up to kMaxBakesPerFrame.
	static constexpr uint32_t kBakesPerFrame = 16;
	static constexpr uint32_t kBacklogPerBake = 16;
	static constexpr uint32_t kMaxBakesPerFrame = 24;
	/// Readbacks a tile must go unrequested before it can be evicted. The 1/8-res feedback flickers
	/// between neighbouring pages, so a shorter age evicts pages still on screen.
	static constexpr uint32_t kEvictAge = 16;
	static constexpr uint32_t kFeedbackDownscale = 8;

	/// Request buffer layout in uints: 16 header (the last 8 its view, from kViewOffset), kMips x 128 bitmap words, kMips x int2 window origins.
	static constexpr uint32_t kHeaderUints = 16;
	static constexpr uint32_t kViewOffset = 8;
	static constexpr uint32_t kBitmapUints = kTableSize * kTableSize / 32;
	static constexpr uint32_t kOriginsOffset = kHeaderUints + kMips * kBitmapUints;
	static constexpr uint32_t kRequestUints = kOriginsOffset + kMips * 2;

	/// A world xy rectangle in absolute world units.
	struct WorldRect
	{
		double minX;
		double minY;
		double maxX;
		double maxY;
	};

	/// A virtual page and the pool tile it bakes into.
	struct Page
	{
		uint32_t mip;
		int32_t x;
		int32_t y;
		uint32_t tileX;
		uint32_t tileY;

		/** @brief Page side in world units. */
		double Side() const { return static_cast<double>(kPageTexels) * kTexel0 * static_cast<double>(1u << mip); }
		/** @brief Texel size in world units. */
		double Texel() const { return kTexel0 * static_cast<double>(1u << mip); }
		/** @brief World rectangle of the page without its border. */
		WorldRect Rect() const
		{
			const double side = Side();
			return { x * side, y * side, (x + 1) * side, (y + 1) * side };
		}
		/** @brief World rectangle of the page including the kBorder texel border: the area its tile covers. */
		WorldRect RectWithBorder() const
		{
			const double side = Side(), border = kBorder * Texel();
			return { x * side - border, y * side - border, (x + 1) * side + border, (y + 1) * side + border };
		}
	};

	/**
	 * @brief Makes the residency empty, for TerrainPages' lane, which owns it from then on. The page table's changes go to a_writes.
	 */
	void SetupGraph(TerrainVTPasses::Writes& a_writes, uint32_t a_tileRows);

	/** @brief True once SetupGraph ran. */
	bool Enabled() const { return enabled; }

	/**
	 * @brief Pages to bake this frame, best Rank first, within the frame's bake budget. Their tiles are reserved. A page `bakeable`
	 * refuses stays requested without taking budget or a tile, and returns on a later frame. So does one that no tile can be freed for.
	 */
	std::vector<Page> TakeBakes(const std::function<bool(const Page&)>& bakeable);

	/**
	 * @brief Notes a baked page as published: the run that baked it encoded its tile and uploaded its page-table entry (TerrainVTPasses).
	 * @param complete False when loaded land over the page was missing from the bake: the page shows, and
	 * bakes again while it is requested.
	 */
	void FinishPage(const Page& page, bool complete = true);

	/** @brief `page`'s place in the page table: its slice is its mip. */
	static uint32_t EntryX(const Page& page) { return static_cast<uint32_t>(page.x) & (kTableSize - 1); }
	static uint32_t EntryY(const Page& page) { return static_cast<uint32_t>(page.y) & (kTableSize - 1); }
	/** @brief The entry that shows `page` from its tile. */
	static uint32_t Entry(const Page& page);

	/** @brief True when `page` already shows from some tile, complete or not. */
	bool Published(const Page& page);

	/** @brief Sends the page-table changes to the writes of SetupGraph. */
	void FlushPageTable()
	{
		if (dirtyMips)
			UploadPageTable();
	}

	/**
	 * @brief Marks every resident page whose tile overlaps the world rectangle stale: it keeps showing and rebakes
	 * into its own tile the next time it is requested.
	 */
	void InvalidateWorldRect(float minX, float minY, float maxX, float maxY);

	/** @brief Evicts every resident page and drops the bake queue. */
	void InvalidateAll();

	/** @brief InvalidateAll for a pool of a_tileRows rows, and sends the whole page table again: the GPU's no longer matches. */
	void ResetTable(uint32_t a_tileRows);

	/** @brief Replaces the request set with a readback's kRequestUints words. */
	void DecodeRequests(const uint32_t* data);

	/** @brief Starts a new window of the counters, with the last one in `shown`. */
	void CloseWindow();

	/// Residency counters, summed over a window of a few seconds; the Debug section shows the last window.
	struct Counters
	{
		uint32_t frames = 0, readbacks = 0, requested = 0, taken = 0, allocFailed = 0, lruEvicted = 0, rectEvicted = 0,
				 allEvicted = 0, entriesCleared = 0, finished = 0, incomplete = 0, skipped = 0, cellChanges = 0, lodUploads = 0;
		uint32_t pending = 0, tilesUsed = 0, tilesReady = 0;      // at the end of the window
		std::array<uint32_t, 12> requestedPerMip{};               // last readback, ready pages included
		uint32_t stagingWaits = 0;                                // lane passes that planned nothing: no staging region was free
		uint32_t firstShown = 0;                                  // finished pages that showed nothing before
		uint32_t blocks = 0, directBlocks = 0, coarseBlocks = 0;  // feedback blocks: all, without a page, with a coarser one
		// At the end of the window, over the pages first shown and still asked for: from the first request to the bake, milliseconds. And the pool's size.
		float delayMedian = 0.0f, delayP95 = 0.0f, delayMax = 0.0f;
		uint32_t tileCount = 0;
	} counters, shown;

private:
	struct Tile
	{
		Page page{};
		bool used = false;
		bool ready = false;  // published in the page table
		uint32_t lastRequested = 0;
	};

	/// The view a readback's requests were marked from.
	struct View
	{
		float3 eye{};
		float3 forward{};
		float zoom = 0.0f;
	};
	/** @brief Whether two views ask for the same pages, but for the feedback's flicker. */
	static bool SameView(const View& a_first, const View& a_second);

	static uint64_t Key(uint32_t mip, int32_t x, int32_t y);
	/**
	 * @brief How much a page matters to `view`, lower first: its distance in page sides. So the pages covering the most screen come
	 * first, and a coarse page before the fine ones over the same ground, which show it until they are baked.
	 */
	double Rank(const Page& page) const;
	uint32_t* TableEntry(const Page& page);

	/** @brief Frees a tile: clears its page-table entry when it still points there. */
	void Evict(uint32_t tileIndex);

	/**
	 * @brief A tile for `page`: a free one, else the one longest unrequested, if for kEvictAge readbacks and never from this view, else
	 * the one whose page ranks last, if behind `page`. -1 if none.
	 * A view can ask for more pages than there are tiles. Within one view a tile only ever goes to a page that ranks better, so the
	 * exchange ends, and the pages left over show coarser ones.
	 */
	int32_t AllocateTile(const Page& page);

	/** @brief Writes the dirty page-table mips. */
	void UploadPageTable();

	bool enabled = false;
	TerrainVTPasses::Writes* writes = nullptr;

	std::array<uint32_t, kTableSize * kTableSize * kMips> cpuTable{};
	uint32_t dirtyMips = 0;

	std::vector<Tile> tiles;
	std::unordered_map<uint64_t, uint32_t> resident;  // page key -> tile index
	std::vector<Page> pending;                        // requested, not baked, from the latest readback
	uint32_t readbackSerial = 0;
	View view;                                                                  // the first of the readbacks that share it (SameView)
	uint32_t viewSerial = 0;                                                    // that readback
	std::unordered_map<uint64_t, std::chrono::steady_clock::time_point> asked;  // pages without a published tile, and when first requested
	std::vector<float> delays;                                                  // of the window's pages, as delayMedian
};
