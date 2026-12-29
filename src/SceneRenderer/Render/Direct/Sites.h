#pragma once

// The CPU-driven pipeline's draw sites. An epoch still commits on the render thread, but its site culls the views on DCLF's pool, and
// the epoch's late pass records direct draws, on the render thread or a late recording worker.
//
// Everything a frame's sites make belongs to its frame slot until the frame's signal on DCLF's CPU-frame timeline completes. The slot's
// next frame waits for it. The ORG latch regions the commits write are in an external run that retires with the same signal.

#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/Api/Passes.h"
#include "SceneRenderer/Render/Direct/Direct.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"

#include <rhi.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace org::services
{
	class NamedVersions;
}

namespace SceneRenderer::Draws
{
	struct BuildDrawsLatch;
	struct PassFrame;
	struct Resources;
}

namespace SceneRenderer::Direct
{
	namespace detail
	{
		struct SiteRun;  // a site's culls and draws this frame (SiteFrame.h)
	}

	/** @brief The draw sites' late passes, last in each site's epoch, in the CPU pipeline's graph only. */
	std::span<const Api::PassDef> SitePassDefs();

	/** @brief Any thread. Whether the frame draws through the direct sites. */
	bool CpuFrame();

	/**
	 * @brief Render thread, frame start, after adoption and before coverage and FrameValues::Kick. In CPU mode takes the frame's slot and
	 * waits for its last signal. Otherwise releases CPU slots as they complete.
	 */
	void FrameStart(std::shared_ptr<const ViewBatchSet> a_set);

	/** @brief Render thread, outside a CPU frame. Releases finished slots, whose batch sets lease backings a new payload version may need. */
	void ReleaseCompletedSlots();

	/** @brief Render thread. The frame's view batches, null in GPU mode. */
	const ViewBatchSet* FrameBatches();

	/** @brief Render thread, before Present. Queues the frame's signal behind its site epochs, once a frame. */
	void QueueFrameSignal();
	/** @brief Render thread, after Present. Queues the signal if QueueFrameSignal did not, and takes the report counters. */
	void EndFrame();

	/** @brief Render thread, end of a site epoch's commit. Keeps the run the commit opened, or was handed, for the late pass. */
	void AdoptSiteRun();
	/** @brief Render thread, at a draw epoch's trigger. Submits the epoch with a_body in its commit. False when it failed. */
	bool ExecuteEpoch(RenderGraphRuntime::Segment a_segment, const std::function<void()>& a_body, std::shared_ptr<const void> a_owner);

	struct MainCommitInputs
	{
		std::shared_ptr<const Draws::PassFrame> shape;          // the revision's shape the commit wrote against
		std::shared_ptr<Draws::Resources> resources;            // the targets, the frame constants, the pool
		const org::services::NamedVersions* adopted = nullptr;  // held by the execution's owner
		const Draws::BuildDrawsLatch* latch = nullptr;          // the segment's BuildDraws latch as written
		std::span<const Draws::GpuCascade> cascades;            // the sun's, colour commit only
		std::span<const Draws::GpuShadowVolume> volumes;        // the local shadow volumes (clamped), colour commit only
	};

	/** @brief Render thread, inside the depth epoch's commit. */
	void DepthCommitted(const MainCommitInputs& a_inputs);

	/** @brief Render thread, inside the colour epoch's commit. Runs the colour site and the forward site's culls, the latter alone in a GPU-driven frame. */
	void ColourCommitted(const MainCommitInputs& a_inputs);

	/** @brief Render thread, at the forward epoch's trigger. Runs the forward site. False without a colour commit this frame. */
	bool ForwardReached(bool a_refraction);

	/** @brief Render thread. Whether a run handed off this frame draws the refraction normals. */
	bool RefractionBegun();

	struct WaterTarget
	{
		rhi::DescriptorSlot view{};
		rhi::ResourceHandle resource{};
	};

	/**
	 * @brief Render thread, at deferred range a_range's engine batch (0 the water mask, 1 the surface). Takes the colour commit's water
	 * run, with the range's alternate programs or not. Null without a colour commit or water member, and in a GPU-driven frame. Valid until
	 * the frame's slot retires.
	 */
	detail::SiteRun* TakeWaterRun(std::uint32_t a_range, bool a_alternate);

	/** @brief Render thread, once the anchor pass's run holds a_run. Calls a_ready when a_run's culls are in: at once, or on the thread that finishes the last. */
	void WhenWaterRunRecordable(const detail::SiteRun& a_run, std::function<void()> a_ready);

	/** @brief The thread recording the anchor pass. Records a_run's water draws into a rendering of a_colours and the main depth. False with nothing to draw. */
	bool RecordWaterDraws(detail::SiteRun* a_run, rhi::CommandList& a_list, std::span<const WaterTarget> a_colours, const WaterTarget& a_depth);

	/** @brief Whether a view's site draws in CPU mode. An epoch whose site is not live is not covered. */
	bool ViewSiteLive(std::uint32_t a_view);

	// The GPU-driven graph's forward family also goes through these sites, because ForwardSortCS can only order draws within a pipeline.
	// Its root states come from the CPU fade stage as an observer, and the GPU's events keep reporting visibility.
	/** @brief Render thread. The frame's batches in either mode. Without them a GPU-driven forward epoch is not covered. */
	const ViewBatchSet* ForwardBatches();
	/** @brief Render thread. Withdraws the run handed off by ForwardReached after the forward epoch failed. */
	void ForwardHandOffCancel();

	/** @brief One report window's totals. */
	struct WindowCounters
	{
		FrameCounters sum;
		std::uint32_t frames = 0;
		std::array<std::uint32_t, static_cast<std::size_t>(Site::kCount)> siteRuns{}, siteEmpty{};  // siteEmpty: recorded sites that drew nothing
		std::uint32_t slotWaits = 0;
		std::uint32_t unsortedForward = 0;  // forward sorts whose upload job failed
		std::uint32_t forwardSkipped = 0;   // GPU-driven frames whose forward draws had no cull frame
		// Depth commits with focus targets, their mark views, and GPU-driven frames whose marks had no cull frame.
		std::uint32_t focusMarkFrames = 0, focusMarkViews = 0, focusMarksSkipped = 0;
		double slotWaitMs = 0.0;
		// CPU time of the render thread from FrameStart to FrameStart, and wall time.
		double renderBusyUs = 0.0, wallUs = 0.0;
	};

	/** @brief Render thread. */
	WindowCounters TakeWindowCounters();

	/** @brief Render thread. The draws by view type of the last frame whose slot was released. */
	const std::array<std::uint32_t, kViewTypes>& LastDrawn();
}
