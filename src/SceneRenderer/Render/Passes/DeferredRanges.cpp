// The deferred ranges' draws: what the colour segment culled into a deferred range, handed to the CS stage whose pass draws it, bucket
// by bucket. Each bucket is one plain indexed indirect draw with its own stencil reference.

// Main/Resources.h first, because volk must precede every Vulkan header.
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Passes/DeferredRanges.h"
#include "SceneRenderer/Extensions/DeferredRanges.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/Passes/DrawHelpers.h"
#include "SceneRenderer/Render/Resources/FrameSlots.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"
#include "SceneRenderer/Render/Revision/Epochs.h"
#include "SceneRenderer/Render/Revision/Shapes.h"

#include "RenderGraph/BufferRefs.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include <OpenRenderGraph/Host/HostAccess.h>
#include <rhi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

namespace SceneRenderer::Draws
{
	namespace
	{
		constexpr std::uint32_t kTargets = Api::kDeferredRangeTargets;

		/** @brief Render thread, inside the range's trigger. The target set a range draws this frame. */
		std::uint32_t VariantNow(const Extensions::DeferredRangeEntry& a_entry)
		{
			const auto& range = a_entry.contribution;
			return range.variant ? std::min(range.variant(), range.variants - 1) : 0u;
		}

		/** @brief Render thread, inside the range's trigger. Whether a range draws its alternate programs this frame. */
		bool AlternateNow(const Extensions::DeferredRangeEntry& a_entry)
		{
			return a_entry.contribution.alternate && a_entry.contribution.alternate();
		}
	}

	struct GpuRange
	{
		std::shared_ptr<const PassFrame> frame;
		// The buffers' versions the colour recording resolved, held with the range.
		std::shared_ptr<const org::BufferVersion> sequences, classCounts, indices;
		std::array<std::uint32_t, kFramePushWords> framePushWords{};
		std::shared_ptr<const void> frameTextures;  // keeps the words' texture table
		std::uint32_t range = 0;
		bool alternate = false;  // draws the buckets' alternate pipelines
		const char* name = nullptr;
	};

	namespace
	{
		/** @brief A range a CS stage draws, since the last report. The render thread's but recorded, which the recording thread counts. */
		struct GpuRangeStats
		{
			std::uint64_t reached = 0, taken = 0, noCommit = 0, noShape = 0, noOwners = 0, noBuffers = 0, empty = 0, unready = 0;
			std::atomic<std::uint64_t> recorded{ 0 };
		};
		std::array<GpuRangeStats, kDeferredRanges> gpuRangeStats;

		/**
		 * @brief The version of a_buffer the colour recording drew from: the one a_versions names, as a recording against them resolves it,
		 * else the current one.
		 */
		std::shared_ptr<const org::BufferVersion> RecordedVersion(const org::services::NamedVersions& a_versions, const Versioned& a_buffer)
		{
			if (!a_buffer)
				return nullptr;
			if (auto version = a_versions.Find(*a_buffer); version && version->buffer)
				return version;
			auto current = a_buffer->Current();
			return current && current->buffer ? current : nullptr;
		}
	}

	std::shared_ptr<const GpuRange> TakeGpuRange(std::uint32_t a_range, std::uint32_t& a_variant, std::shared_ptr<const void>& a_owners)
	{
		a_variant = 0;
		a_owners.reset();
		if (a_range >= kDeferredRanges || AttachedGraphConditions().cpuPipeline)
			return nullptr;
		const auto& entry = Extensions::DeferredRanges()[a_range];
		if (!entry.taken)
			return nullptr;
		auto& stats = gpuRangeStats[a_range];
		++stats.reached;
		auto commit = IndirectDraws::Get().TakeColourCommit(a_range);
		switch (commit.missing) {
		case ColourCommit::Missing::None:
			break;
		case ColourCommit::Missing::NoCommit:
			++stats.noCommit;
			return nullptr;
		case ColourCommit::Missing::NoShape:
			++stats.noShape;
			return nullptr;
		case ColourCommit::Missing::NoOwners:
			++stats.noOwners;
			return nullptr;
		case ColourCommit::Missing::Empty:
			++stats.empty;
			return nullptr;
		}
		const auto& resources = *commit.resources;
		auto range = std::make_shared<GpuRange>();
		range->sequences = RecordedVersion(*commit.versions, resources.sequences);
		range->classCounts = RecordedVersion(*commit.versions, resources.classCounts);
		range->indices = resources.pool ? RecordedVersion(*commit.versions, resources.pool->indices) : nullptr;
		if (!range->sequences || !range->classCounts || !range->indices) {
			++stats.noBuffers;
			return nullptr;
		}
		range->framePushWords = MainFramePushWords(resources.frameConstantsAddress, resources.frameConstantsRef, resources.frameBlocks.get());
		// A stage's pass draws the range under a run of its own, which no commit of DCLF's writes.
		HeldFrameWords(range->framePushWords, resources.frameBlocks.get(), range->frameTextures);
		range->range = a_range;
		range->alternate = AlternateNow(entry);
		range->name = entry.colourRange.c_str();
		range->frame = std::move(commit.shape);
		a_variant = VariantNow(entry);
		a_owners = std::move(commit.owners);
		++stats.taken;
		return range;
	}

	void RecordGpuRange(const GpuRange& a_range, rhi::CommandList& a_list, std::span<const Direct::WaterTarget> a_colours, const Direct::WaterTarget& a_depth)
	{
		if (!a_range.frame || a_colours.empty() || a_colours.size() > kTargets)
			return;
		auto* host = RenderGraphRuntime::Get().Host();
		if (!host)
			return;
		const auto& frame = *a_range.frame;
		// The colour epoch wrote the buckets' arguments and counts, and this pass declares none of DCLF's buffers.
		auto full = rhi::FullMemoryBarrier();
		rhi::BarrierBatch barrier{};
		barrier.globals = { &full, 1u };
		a_list.Barriers(barrier);
		a_list.SetDescriptorHeaps(frame.resourceHeap, frame.samplerHeap);
		std::array<rhi::ColorAttachment, kTargets> colours{};
		for (std::size_t i = 0; i < a_colours.size(); ++i) {
			colours[i].rtv = a_colours[i].view;
			colours[i].resource = a_colours[i].resource;
			colours[i].loadOp = rhi::LoadOp::Load;
			colours[i].storeOp = rhi::StoreOp::Store;
		}
		rhi::DepthAttachment depth{};
		depth.dsv = a_depth.view;
		depth.resource = a_depth.resource;
		depth.depthLoad = rhi::LoadOp::Load;
		depth.depthStore = rhi::StoreOp::Store;
		depth.stencilLoad = rhi::LoadOp::Load;
		depth.stencilStore = rhi::StoreOp::Store;
		rhi::PassBeginInfo begin{};
		begin.width = frame.width;
		begin.height = frame.height;
		begin.minDepth = frame.minDepth;
		begin.maxDepth = frame.maxDepth;
		begin.colors = { colours.data(), static_cast<std::uint32_t>(a_colours.size()) };
		begin.depth = &depth;
		begin.debugName = a_range.name;
		a_list.BeginPass(begin);
		a_list.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
		// The plain draws' layout and frame push data, as the colour pass's plain buckets have.
		a_list.BindLayout(frame.indirect.zLayout);
		a_list.PushConstants(rhi::ShaderStage::AllGraphics, 0, kFramePushBinding, 0, kFramePushWords, a_range.framePushWords.data());
		a_list.SetIndexBuffer(rhi::IndexBufferView{ a_range.indices->buffer->GetAPIResource().GetHandle(), 0, 0, rhi::Format::R16_UInt });
		const auto sequences = a_range.sequences->buffer->GetAPIResource().GetHandle();
		const auto sequencesRef = ::RenderGraph::MakeBufferRef(org::host::Device(*host), sequences, 0, std::source_location::current());
		const auto counts = a_range.classCounts->buffer->GetAPIResource().GetHandle();
		// The buckets come ordered by stencil reference, so the reference is set once per run of equal ones.
		std::uint32_t reference = ~0u;
		for (const auto& call : frame.deferred[a_range.range]) {
			if (call.stencilRef != reference) {
				reference = call.stencilRef;
				a_list.SetStencilRef(reference);
			}
			RecordBucketDraw(a_list, PlainDepthDraws(frame.indirect), sequences, sequencesRef, call.first, a_range.alternate ? call.alternate : call.pipeline, counts, call.countWord, call.capacity);
		}
		a_list.EndPass();
		// A list's reference starts at 0, and later passes on this list expect that.
		a_list.SetStencilRef(0);
		gpuRangeStats[a_range.range].recorded.fetch_add(1, std::memory_order_relaxed);
	}

	bool GpuRangeHostsReady()
	{
		for (std::uint32_t r = 0; r < kDeferredRanges; ++r) {
			const auto& entry = Extensions::DeferredRanges()[r];
			if (!entry.taken || !entry.contribution.hostReady || entry.contribution.hostReady())
				continue;
			++gpuRangeStats[r].unready;
			static std::atomic<bool> logged{ false };
			if (!logged.exchange(true, std::memory_order_relaxed))
				logger::info("[DCLF] deferred range {}: the stage pass that draws it is not in the frame's graphs yet, so the frame claims no draws", entry.name);
			return false;
		}
		return true;
	}

	std::string TakeGpuRangeReport()
	{
		std::string text;
		for (std::uint32_t r = 0; r < kDeferredRanges; ++r) {
			const auto& entry = Extensions::DeferredRanges()[r];
			if (!entry.taken)
				continue;
			auto& f = gpuRangeStats[r];
			const auto recorded = f.recorded.exchange(0, std::memory_order_relaxed);
			const bool failed = f.noShape || f.noOwners || f.noBuffers;
			text += fmt::format("[DCLF] deferred range {} (drawn by its stage): reached {} batches, {} handed to the stage, {} recorded; not handed: {} without this frame's colour "
								"commit, {} with no bucket, {} without the colour shape, {} without owners, {} without the buffers{}; {} frames claimed nothing for want of its "
								"stage pass\n",
				entry.name, f.reached, f.taken, recorded, f.noCommit, f.empty, f.noShape, f.noOwners, f.noBuffers, failed ? " <- NO COLOUR PAYLOAD" : "", f.unready);
			f.reached = f.taken = f.noCommit = f.noShape = f.noOwners = f.noBuffers = f.empty = f.unready = 0;
		}
		return text;
	}

	void* TakeCpuRange(std::uint32_t a_range, std::uint32_t& a_variant)
	{
		a_variant = 0;
		if (a_range >= kDeferredRanges || !AttachedGraphConditions().cpuPipeline)
			return nullptr;
		const auto& entry = Extensions::DeferredRanges()[a_range];
		if (!entry.taken)
			return nullptr;
		a_variant = VariantNow(entry);
		return Direct::TakeWaterRun(a_range, a_variant, AlternateNow(entry));
	}
}
