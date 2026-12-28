#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "RenderGraph/Backend.h"
#include "RenderGraph/BuildManager.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/BoundaryCheck.h"
#include "RenderGraph/Frame/Variables.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Observe/ReportEvents.h"
#include "SceneRenderer/Render/Epochs/BuildState.h"
#include "SceneRenderer/Render/Epochs/ScheduleExecutor.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Settings/Toggles.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <rhi_interop_vulkan.h>
#include <string>
#include <utility>
#include <vector>

namespace SceneRenderer::Draws
{
	namespace
	{
		// The adoption point's thread: the defaults until the first UpdateGraphConditions.
		std::shared_ptr<const GraphConditions> requested = std::make_shared<const GraphConditions>();
		// Every attached value is kept, so a reference AttachedGraphConditions handed out stays valid while another thread swaps it.
		std::mutex attachedMutex;
		std::vector<std::shared_ptr<const GraphConditions>> attachedKept;  // attachedMutex
		std::atomic<const GraphConditions*> attachedConditions{ nullptr };
		std::atomic<bool> builtForCpu{ false };
		// The adoption point's thread: whether the first conditions were made. Until DCLF's first build point a Begin leaves them alone.
		bool firstMade = false;
		// The adoption point's thread: DCLF's first build point ran, so the next adoption point makes the first conditions.
		bool firstWanted = false;

	}

	bool GraphBuiltForCpu()
	{
		return builtForCpu.load(std::memory_order_acquire);
	}

	GpuPipelineSupport GpuPipelineSupported()
	{
		static std::atomic<GpuPipelineSupport> known{ GpuPipelineSupport::Unknown };
		if (const auto support = known.load(std::memory_order_acquire); support != GpuPipelineSupport::Unknown)
			return support;
		const auto& pipelines = DrawPipelines::Get();
		const auto* host = RenderGraphRuntime::Get().Host();
		::ShaderFeatureInfo features{};
		if (!pipelines.Enabled() || !host || !rhi::IsOk(host->Device().QueryFeatureInfo(&features.header)))
			return GpuPipelineSupport::Unknown;
		// Vulkan: Pascal reports unbounded tables, but without mutable descriptors BasicRHI runs it on the descriptor-sets model.
		const bool legacy = ::RenderGraph::Backend::IsD3D12() ?
		                        !features.unifiedResourceHeaps :
		                        (!features.unboundedDescriptorTables ||
									rhi::vulkan::GetBindingModel(host->Device()) == rhi::vulkan::BindingModel_DescriptorSets);
		const auto support = !pipelines.GpuDriven() ? GpuPipelineSupport::None : legacy ? GpuPipelineSupport::Poor :
		                                                                                  GpuPipelineSupport::Full;
		auto expected = GpuPipelineSupport::Unknown;
		if (known.compare_exchange_strong(expected, support, std::memory_order_acq_rel) && support != GpuPipelineSupport::Full)
			logger::info("[DCLF] {}", support == GpuPipelineSupport::None ?
										  "the GPU has no counted indirect draws: every cell draws CPU-driven" :
										  "the GPU has the legacy binding model: the auto pipeline draws exteriors CPU-driven too (CS_DCLF_PIPELINE=gpu for the GPU pipeline)");
		return support;
	}

	bool CpuPipelineForCell(const ToggleSet& a_set, bool a_interior)
	{
		const auto support = GpuPipelineSupported();
		if (support == GpuPipelineSupport::None || a_set.pipeline != Pipeline::Auto)
			return support == GpuPipelineSupport::None || a_set.pipeline == Pipeline::Cpu;
		return a_interior || support == GpuPipelineSupport::Poor;
	}

	void FirstGraphConditions()
	{
		if (firstMade)
			return;
		firstWanted = true;
		// Builds are asked for only at a boundary: outside the adoption point the first conditions wait for the next Begin's
		// UpdateGraphConditions.
		if (RenderGraph::Frame::Boundary::InAdoptionPoint())
			UpdateGraphConditions();
	}

	void UpdateGraphConditions()
	{
		// Before DCLF's first build point nothing of DCLF runs, so its builds are not asked for (a main menu Begin).
		if (!firstMade) {
			if (!firstWanted)
				return;
			firstMade = true;
		}
		// Made from the adopted values at every call. Only a change asks for builds.
		GraphConditions next;
		next.interior = RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::Interior());
		const auto toggles = Toggles::Get().Active();
		next.twoPassOcclusion = toggles.cullMode == CullMode::Occlusion;
		// A pipeline change rebuilds DCLF's graphs. Frames keep the old ones until a Begin adopts a scene recorded on the new ones,
		// with these conditions (its build state's). Entering or leaving an interior rebuilds the graph anyway.
		next.cpuPipeline = CpuPipelineForCell(toggles, next.interior);
		next.objectPicture = !next.cpuPipeline && DCLF::Diagnostics::objectPicture.wanted && DCLF::Diagnostics::objectPicture.wanted();
		if (next == *requested)
			return;
		logger::info("[DCLF] graph conditions: {} cell, {}, {} pipeline{}; the graph is rebuilt", next.interior ? "interior" : "exterior",
			next.twoPassOcclusion ? "two-pass occlusion" : "no occlusion pass (portal and frustum culling)", next.cpuPipeline ? "CPU" : "GPU", next.objectPicture ? ", with a capture's object picture" : "");
		requested = std::make_shared<const GraphConditions>(std::move(next));
		// The frame takes the new conditions with the snapshot recorded on the new graphs, at a Begin (PublishAttachedBuildState).
		// Only DCLF's epochs are rebuilt. A hosted segment has no graph of its own.
		RenderGraph::Builds::Wanted rebuild;
		for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(RenderGraphRuntime::Segment::Count); ++segment)
			if (SceneRenderer::IsDclfSegment(static_cast<RenderGraphRuntime::Segment>(segment)))
				rebuild.epochs.push_back(RenderGraphRuntime::EpochOf(static_cast<RenderGraphRuntime::Segment>(segment)));
		RenderGraph::Builds::Ask(std::move(rebuild), "Drawcall Limit Fix's graph conditions changed");
	}

	std::shared_ptr<const GraphConditions> RequestedGraphConditions()
	{
		return requested;
	}

	void AttachGraphConditions(std::shared_ptr<const GraphConditions> a_conditions)
	{
		if (!a_conditions)
			return;
		const auto* raw = a_conditions.get();
		{
			std::scoped_lock lock(attachedMutex);
			if (attachedConditions.load(std::memory_order_relaxed) == raw)
				return;
			attachedKept.push_back(std::move(a_conditions));
		}
		attachedConditions.store(raw, std::memory_order_release);
		builtForCpu.store(raw->cpuPipeline, std::memory_order_release);
	}

	const GraphConditions& AttachedGraphConditions()
	{
		static const GraphConditions kDefaults;
		const auto* conditions = attachedConditions.load(std::memory_order_acquire);
		return conditions ? *conditions : kDefaults;
	}

	bool OcclusionTested(const GraphConditions& a_conditions, const Resources& a_resources, const PassFrame& a_frame)
	{
		return a_resources.hzb && a_conditions.twoPassOcclusion && !a_conditions.cpuPipeline && a_frame.cullMode == CullMode::Occlusion && a_frame.width && a_frame.height;
	}
}
