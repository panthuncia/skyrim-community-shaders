#pragma once

#include "Features/ExtendedMaterials/LodTerrain.h"
#include "Features/ExtendedMaterials/TerrainVT.h"
#include "Features/ExtendedMaterials/TerrainVTBake.h"
#include "Features/ExtendedMaterials/TerrainVTPasses.h"
#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Async/LatestSlot.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

/**
 * @brief Decides which terrain virtual texture pages to bake, on a lane of the shared executor.
 *
 * The lane owns TerrainVT's residency, TerrainVTBake's record of the loaded land and LodTerrain's window. The render thread tells it what it sees
 * (BeginFrame, SeeDraws) and takes one plan at a time: uploads already in staging memory, and the pages to bake. The plan stays until a commit
 * takes it (TakeWork), and once that work is submitted the pages it baked are reported (WorkDone). A page whose loaded land did not draw stays requested. The next plan follows that report.
 * So nothing waits: until a page is there, land shows a coarser page or blends its layers itself (Lighting.hlsl).
 *
 * A worldspace change makes every page wrong at once, and so does a new pool after a resize. The render thread then uploads an empty page table made at setup, and takes from a plan
 * of another worldspace only its LOD data and layers, which are keyed.
 */
class TerrainPages
{
public:
	TerrainPages(TerrainVT& a_residency, TerrainVTBake& a_bake, LodTerrain& a_lod) :
		residency(a_residency), bake(a_bake), lod(a_lod) {}

	/** @brief At SetupResources, after TerrainVTPasses'. */
	void Setup();

	/** @brief A page of a plan. Its index in the plan is its scratch tile and land layer. */
	struct PlannedPage
	{
		TerrainVT::Page page;
		TerrainVT::WorldRect rect;  // the ground baked into its tile, border included
		bool land = false;          // loaded land reaches into it
	};
	struct Plan
	{
		std::uint64_t world = 0;
		std::shared_ptr<const TerrainVTPasses::Upload> content;  // LOD data and layers: right in any worldspace
		std::shared_ptr<const TerrainVTPasses::Upload> window;   // the window's constants
		std::shared_ptr<const TerrainVTPasses::Upload> table;    // the page table
		std::vector<PlannedPage> pages;
	};

	/** @brief Render thread, at the frame's start, with the frame's land cells and seams. a_land: an exterior behind no loading screen. */
	void BeginFrame(const std::vector<LandCell>& a_landCells, const std::shared_ptr<const LandscapeSeamsDrawn>& a_seams, std::uint64_t a_contentKey, bool a_land);

	/** @brief Render thread: the pages whose loaded land this frame should draw, or null. The land of all of them, or of none (LandDrawn). */
	const Plan* LandToDraw() const;
	void LandDrawn() { landDrawn = true; }

	/** @brief Adds the loaded land quads of one scene. Holds the scene. The lane calls it at most once, and drops it. */
	using LandQuads = std::function<void(std::vector<TerrainVTBake::GraphQuad>&)>;
	/** @brief Render thread: the last BeginFrame had a worldspace. Without one no page bakes, so a scene's land is of no use. */
	bool HasWorld() const { return worldSpace != nullptr; }
	/** @brief Render thread: the land of the scene the land draws use from now on, before they draw. */
	void SeeLand(LandQuads a_land);

	/** @brief Any thread. Every page bakes again, as after a shader reload. */
	void Reset() { resets.fetch_add(1, std::memory_order_relaxed); }

	/** @brief Any thread. The LAND is read again as well, as in a new worldspace: its textures can differ with the season. */
	void Reread() { reread.store(true, std::memory_order_relaxed); }

	/** @brief Render thread. The lane's counters over its last window. */
	const TerrainVT::Counters& Shown();

	/** @brief What a test run shows. Any thread. */
	enum class TestMode : std::uint8_t
	{
		Pages,
		Direct,  // no pages: all land blends its layers itself
		Broken,  // some pages hold other ground
	};
	void SetTestMode(TestMode a_mode) { testMode.store(a_mode, std::memory_order_relaxed); }

private:
	struct State
	{
		LodTerrain::View view;
		std::vector<LandCell> landCells;
		std::shared_ptr<const LandscapeSeamsDrawn> seams;
		std::uint64_t contentKey = 0;
		std::uint32_t tileRows = 0;  // the pool's, which change only with view.world
		bool pages = true;
		bool broken = false;  // TestMode::Broken
	};
	struct Feedback
	{
		std::uint64_t world = 0;
		std::vector<std::uint32_t> words;
	};
	/** @brief The report of a submitted plan. */
	struct Done
	{
		std::uint32_t baked = 0;                           // bit i is set when page i of the plan baked
		std::shared_ptr<const LandscapeSeamsDrawn> seams;  // the frame's: the land it drew has these seams or newer ones
	};
	using Event = std::variant<std::monostate, Done, LandQuads>;

	/** @brief TerrainVTPasses' sources. A frame asks for the ground first. */
	std::vector<std::shared_ptr<const TerrainVTPasses::Upload>> TakeGround();
	void GroundDone() { groundTaken.clear(); }
	TerrainVTPasses::Work TakeWork();
	/** @brief The work is submitted: the lane hears of the pages it baked. */
	void WorkDone();

	void Run();
	void ScanLand(const LandQuads& a_land);
	void Finish(const Done& a_done);
	void Report();

	TerrainVT& residency;
	TerrainVTBake& bake;
	LodTerrain& lod;
	org::async::SerializedTaskPump* lane = nullptr;

	// Render thread to lane. A scene is queued ahead of the report of the pages it drew.
	RenderGraph::Frame::LatestSlot<State, RenderGraph::Frame::WholeValue> states;
	RenderGraph::Frame::LatestSlot<Feedback, RenderGraph::Frame::WholeValue> feedbacks;
	RenderGraph::Frame::EventQueue<Event, 64> events;
	std::atomic<std::uint32_t> resets{ 0 };
	std::atomic<bool> reread{ false };
	std::atomic<TestMode> testMode{ TestMode::Pages };
	// Lane to render thread.
	RenderGraph::Frame::LatestSlot<Plan, RenderGraph::Frame::WholeValue> plans;
	RenderGraph::Frame::LatestSlot<TerrainVT::Counters, RenderGraph::Frame::WholeValue> windows;

	// Render thread.
	std::unique_ptr<Plan> plan;
	std::shared_ptr<const TerrainVTPasses::Upload> emptyTable, emptyWindow;  // no page, and a window without data
	std::uint64_t world = 0;
	RE::TESWorldSpace* worldSpace = nullptr;
	std::shared_ptr<const LandscapeSeamsDrawn> seams;  // this frame's
	TestMode mode = TestMode::Pages;
	std::uint32_t tileRows = 0;  // the pool's this frame
	bool tableStale = false;     // the GPU's page table is another worldspace's or another pool's
	bool windowStale = false;    // and so are its window's constants
	bool landDrawn = false;
	std::vector<std::shared_ptr<const TerrainVTPasses::Upload>> groundTaken;  // until submitted. A dropped stage's go with the next.
	bool workTaken = false;                                                   // work was taken and is not submitted yet
	std::optional<Done> report;                                               // that work's plan, for the lane
	TerrainVT::Counters shown;

	// The lane's.
	TerrainVTPasses::Writes contentWrites, windowWrites, tableWrites;
	State state;
	bool seen = false;         // a state came
	bool outstanding = false;  // the last plan's report has not come
	std::vector<PlannedPage> planned;
	std::uint64_t laneWorld = 0;
	std::vector<TerrainVTBake::GraphQuad> quads;
	std::chrono::steady_clock::time_point windowStart{};
	bool reported = false;  // the last window's line was logged with bakes in it
};
