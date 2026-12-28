#pragma once

// What the frame's driver asks of the frame anchors: who renders, the frame's start and end, and the graphs. A feature has no use for it
// (tools/layer-rules.txt refuses the include). What a feature may call is in FrameAnchors.h.

#include "RenderGraph/FrameAnchors.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace FrameAnchors
{
	/** @brief Makes the calling thread the render owner, at each engine frame start (Renderer::Begin, SE 75460, AE 77245). */
	void ClaimRenderOwnership();

	/** @brief Records the calling thread as the engine's main thread. SKSE loads plugins there. */
	void LatchMainThread();

	/** @brief Ends the world steps of stage a_segment for this frame (the post chain's steps of the post+UI stage). Their anchors' later
	*  taps go to the stage's other steps or to none, as after a stage that ended. Render owner. */
	void EndWorldSteps(RenderGraph::Frame::SegmentId a_segment);

	/** @brief At Renderer::Begin, each declared segment takes its slot's schedule for the frame. Nothing waits.
	*  A segment with no schedule on the attached build is absent, with graph 0. */
	void BeginFrame(RenderGraph::Frame::Description& a_frame);

	/** @brief The CS stages' epochs. Empty before Initialize. */
	std::vector<std::uint32_t> SegmentEpochs();

	/** @brief GPU work is about to be submitted. Stages whose commit point this is commit first. Render owner. */
	void BeforeGpuWork(const char* a_why, std::uint32_t a_segment = UINT32_MAX);

	/** @brief Whether a segment value is a CS stage's that is not in the frame: the runtime leaves it out everywhere. */
	bool IsUnusedSegment(std::uint32_t a_segment);

	/** @brief A CS stage segment's names for events, logs and the profiler. */
	struct SegmentNames
	{
		const char* label;
		const char* inputs;
		const char* profiler;
	};
	const SegmentNames* NamesOf(std::uint32_t a_segment);

	/** @brief Setup's build point. Builds the graphs waiting clients need before the first frame. Returns whether all joined.
	*  After the first present builds go to the build manager, and this returns false. */
	bool BuildPending(std::string_view a_caller);

	/** @brief Before the first frame, asks for the UI stage's recording for every slot. Nothing waits; each slot switches it in once recorded. */
	void PrimeStages(std::string_view a_caller);

	/** @brief Inserts the CS stages' epochs into a_epochs at their place in the frame. The first call fixes the stages for the session. */
	void AddToFrame(std::vector<std::uint32_t>& a_epochs);

	/** @brief Initialize, once, with the host made and no graph built: adds the anchors' extension. */
	void Attach(org::GraphHost& a_host);
}
