#pragma once

#include "RenderGraph/Frame/FrameDescription.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace org
{
	struct ScheduleTrace;
	class GraphHost;
	class RenderGraph;
}

/**
* @brief CS's frame as a fixed, ordered list of stages, one recipe per frame kind (Frame/RecipeTable.h). Recipe order is pass order. A check
* proves that every resource a pass reads is written earlier, comes from the previous frame, or from outside the graphs. It
* reads the schedules of the graphs as built.
*
* Keep this header free of ORG includes.
*/
namespace RenderGraph::Frame::Recipes
{
	/** @brief The world recipe's stages, in frame order. Those without "CS:" are the scene renderer's. */
	enum class StageId : std::uint8_t
	{
		Shadows,      // the shadow views and Skylighting's occlusion
		PreDepth,     // CS: the frame's start, the EarlyPrepass clients and the clears that DCLF does not host
		Depth,        // the Z-prepass and first-person depth
		PreMain,      // CS: the depth copy, Terrain Blending, the Prepass clients and the main pass's sky
		Opaque,       // the main opaque pass
		Deferred,     // CS: the deferred passes, the composite and the water
		Forward,      // the blended objects
		Sun,          // CS: the precipitation, the sun's occlusion query, and the water when under it
		FirstPerson,  // the first person's colour
		Ui,           // CS: post and UI, in every frame kind
		Count
	};
	inline constexpr std::uint32_t kStages = static_cast<std::uint32_t>(StageId::Count);

	enum class Owner : std::uint8_t
	{
		Cs,        // one revision-driven epoch, recorded per description and frame slot
		Fragment,  // the scene renderer's own graphs, recorded off the frame and adopted as its fragment
	};

	/** @brief "pre-main". */
	const char* StageName(StageId a_stage);

	struct PositionedEpoch
	{
		std::uint32_t epoch = 0;
		StageId stage = StageId::Count;
		Owner owner = Owner::Cs;
	};
	/** @brief Every epoch of the world recipe. Any thread, after init. */
	std::vector<PositionedEpoch> PositionedEpochs();

	/** @brief a_capture means a frozen world's capture frame. */
	bool KindHas(Kind a_kind, bool a_capture, SegmentId a_segment);
	/** @brief For the log. Empty when both kinds have the same recipe. */
	std::string DiffKinds(Kind a_from, bool a_fromCapture, Kind a_to, bool a_toCapture);

	/** @brief An epoch graph's schedule as it was built. Null before one is selected. */
	std::shared_ptr<const org::ScheduleTrace> TraceEpochGraph(org::RenderGraph& a_graph, std::uint32_t a_epoch);

	/** @brief Whether the check reads this epoch's schedule. Any thread, after init. */
	bool Traced(std::uint32_t a_epoch);

	/** @brief On the build thread: checks a new build before it attaches, once every epoch has a build. A bad read order stops development builds. */
	void Accept(std::uint32_t a_epoch, const std::shared_ptr<const org::ScheduleTrace>& a_trace);

	/** @brief The build manager calls it at attach. Any thread. */
	void NoteTrace(std::uint32_t a_epoch, std::uint64_t a_generation, std::shared_ptr<const org::ScheduleTrace> a_trace);

	/** @brief trace is null before the epoch's build. */
	struct StageTrace
	{
		std::uint32_t epoch = 0;
		StageId stage = StageId::Count;
		Owner owner = Owner::Cs;
		std::shared_ptr<const org::ScheduleTrace> trace;
	};
	/** @brief The world recipe's epochs in frame order. Any thread, after init. */
	std::vector<StageTrace> StageTraces();

	/** @brief At Renderer::Begin: rechecks and prints the recipe on the shared executor when an epoch runs a new build. */
	void Check(org::GraphHost& a_host);

	/** @brief The next Check writes every epoch's schedule (graph-trace-<frame>/epoch-<n>.txt in the log folder). Any thread. */
	void RequestGraphTrace();
}
