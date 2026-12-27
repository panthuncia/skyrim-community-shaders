// The main opaque pass: DCLF's draws in the Z-prepass (both phases) and in the main colour pass, plus the draw families' and
// main ranges' draws.

// Main/Resources.h first, because volk must precede every Vulkan header.
#include "Features/DrawcallLimitFix/Features/MainView/MainView.h"
#include "SceneRenderer/Api/Epochs.h"
#include "SceneRenderer/Extensions/MainRanges.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Gpu/Pipelines/FoliageVisibility.h"
#include "SceneRenderer/Gpu/Pipelines/PipelineCensus.h"
#include "SceneRenderer/Render/DrawFamilies/FamilySlots.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Passes/DrawHelpers.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"
#include "SceneRenderer/Render/Revision/Epochs.h"
#include "SceneRenderer/Render/Revision/Shapes.h"
#include "SceneRenderer/Scene/Model/Records.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/RemoteControl/GpuCounters.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <rhi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace SceneRenderer::Draws
{

	namespace
	{
		/** @brief Records a draw family's draw for a family prepared with its pipelines. */
		void RecordFamily(std::size_t a_family, const PassBindings& a_bindings, const PreparedDraws& a_prepared, org::PassRecordContext& a_recording,
			rhi::CommandList& a_commands, Api::DrawFamilyPass a_pass)
		{
			const auto& drawn = a_prepared.families[a_family];
			const auto& indices = a_bindings.familyIndices[a_family];
			Extensions::DrawFamilies()[a_family].contribution.main.record({ a_commands, a_pass, drawn.drawn, drawn.row,
				a_recording.Resolve(a_bindings.familyArguments[a_family]).GetHandle(), {}, {},
				indices.globalResourceID ? a_recording.Resolve(indices).GetHandle() : rhi::ResourceHandle{} });
			// The pass's later draws read the index pool.
			if (indices.globalResourceID && a_bindings.pool.globalResourceID)
				a_commands.SetIndexBuffer(rhi::IndexBufferView{ a_recording.Resolve(a_bindings.pool).GetHandle(), 0, 0, rhi::Format::R16_UInt });
		}

		/** @brief What MainOpaquePass::Record's stages share. */
		struct MainRecording
		{
			const PassFrame& frame;
			rhi::CommandList& commands;
			rhi::ResourceHandle sequences;
			const rhi::PassBeginInfo& begin;  // depth attached, no colours
			const rhi::DepthAttachment& depth;
			PassStats* stats;
			std::uint32_t statsSlot;  // the run's statistics range (PassStats::RangeOf)
		};

		/**
		 * @brief The Z-prepass draws, one plain indexed indirect draw per bucket.
		 * A plain draw cannot bind its own vertex buffer or push data, so the vertex stage fetches through its sequence (Lighting.hlsl).
		 */
		void RecordDepthDraws(const PassBindings& a_bindings, const PreparedDraws& a_prepared, org::PassRecordContext& a_recording, const MainRecording& a_pass)
		{
			const auto& frame = a_pass.frame;
			auto& commands = a_pass.commands;
			const auto sequences = a_pass.sequences;
			const auto& begin = a_pass.begin;
			auto* stats = a_pass.stats;
			const std::uint32_t statsSlot = a_pass.statsSlot;
			const auto depthKind = a_prepared.phaseTwo ? PassStats::kDepthPhaseTwo : PassStats::kDepth;
			// The query covers the families' ID passes too, so it begins and ends outside every raster pass.
			if (stats) {
				stats->Start(commands, statsSlot, depthKind);
				stats->Begin(commands, statsSlot, depthKind);
			}
			commands.BeginPass(begin);
			commands.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
			commands.BindLayout(frame.indirect.zLayout);
			PushFrameWords(commands, a_prepared.framePushWords, a_prepared.frameTextures.get(), a_recording.Run());
			commands.SetIndexBuffer(rhi::IndexBufferView{ a_recording.Resolve(a_bindings.pool).GetHandle(), 0, 0, rhi::Format::R16_UInt });
			const auto counts = a_recording.Resolve(a_bindings.bucketCounts).GetHandle();
			const RenderGraph::BufferRef sequencesRef = SceneRenderer::Draws::RecordingBufferRef(a_recording, a_bindings.sequences);
			const std::uint64_t phaseBase = a_prepared.phaseTwo ? std::uint64_t(frame.sequenceDraws) : 0;
			auto drawCall = [&](const PassFrame::ZCall& a_call, rhi::PipelineHandle a_pipeline, bool a_offsetDepth) {
				RecordBucketDraw(commands, PlainDepthDraws(frame.indirect), sequences, sequencesRef, phaseBase + a_call.first, a_pipeline, counts, a_call.bucket,
					a_call.capacity, a_offsetDepth);
			};
			// Near terrain twins draw with Terrain Blending's depth offset, as its depth hook does (OFFSET_DEPTH).
			bool terrainNear = false;
			const auto writesIds = [&](const PassFrame::ZCall& a_call) { return a_prepared.ids && a_call.foliageIds.valid(); };
			for (const auto& call : frame.zCalls) {
				if (writesIds(call))
					continue;
				drawCall(call, call.pipeline, call.terrainNear);
				terrainNear = terrainNear || call.terrainNear;
			}
			const auto familyPass = a_prepared.phaseTwo ? Api::DrawFamilyPass::DepthPhaseTwo : Api::DrawFamilyPass::Depth;
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
				if (a_prepared.families[f].drawn && !Extensions::Resolves(f))
					RecordFamily(f, a_bindings, a_prepared, a_recording, commands, familyPass);
			commands.EndPass();
			// The draws that write IDs go after the buckets, which hide part of them: foliage, then the families. The other draws attach no
			// colour target, which keeps their depth-only rate. Phase one's pass starts the frame's IDs, so it runs without a draw too.
			if (a_prepared.ids) {
				rhi::ColorAttachment ids{};
				ids.rtv = a_recording.View(a_bindings.ids);
				ids.resource = a_recording.Resolve(a_bindings.ids.Resource()).GetHandle();
				ids.loadOp = a_prepared.phaseTwo ? rhi::LoadOp::Load : rhi::LoadOp::Clear;
				ids.clear.rgba[3] = 0.0f;  // all zero: no ID
				rhi::PassBeginInfo idBegin = begin;
				idBegin.colors = { &ids, 1u };
				idBegin.debugName = "DCLF IDs";
				commands.BeginPass(idBegin);
				commands.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
				commands.BindLayout(frame.indirect.zLayout);
				PushFrameWords(commands, a_prepared.framePushWords, a_prepared.frameTextures.get(), a_recording.Run());
				for (const auto& call : frame.zCalls)
					if (writesIds(call))
						drawCall(call, call.foliageIds, false);
				for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
					if (a_prepared.families[f].drawn && Extensions::Resolves(f))
						RecordFamily(f, a_bindings, a_prepared, a_recording, commands, familyPass);
				commands.EndPass();
			}
			if (stats)
				stats->End(commands, statsSlot, depthKind);
			// Draw the twins again without the offset into Terrain Blending's terrain depth. BlendPrepassDepths reads it after this epoch.
			if (terrainNear && a_prepared.terrainDepth) {
				rhi::DepthAttachment terrainDepth = a_pass.depth;
				terrainDepth.dsv = a_recording.View(a_bindings.terrainDepth);
				rhi::PassBeginInfo terrainBegin = begin;
				terrainBegin.depth = &terrainDepth;
				terrainBegin.debugName = "DCLF terrain depth";
				commands.BeginPass(terrainBegin);
				commands.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
				commands.BindLayout(frame.indirect.zLayout);
				PushFrameWords(commands, a_prepared.framePushWords, a_prepared.frameTextures.get(), a_recording.Run());
				commands.SetIndexBuffer(rhi::IndexBufferView{ a_recording.Resolve(a_bindings.pool).GetHandle(), 0, 0, rhi::Format::R16_UInt });
				for (const auto& call : frame.zCalls)
					if (call.terrainNear)
						drawCall(call, call.pipeline, false);
				commands.EndPass();
			}
			if (stats)
				stats->Resolve(commands, statsSlot, depthKind);
		}

		/** @brief The colour segment's passes, whose plain bucket draws share one layout, push data and index buffer. */
		struct ColourPasses
		{
			rhi::PassBeginInfo mainBegin;
			rhi::PassBeginInfo decalBegin;
			rhi::PassBeginInfo decalDepthBegin;
			bool anyDecals = false;      // any range of the second pass drawn
			bool anyDecalDepth = false;  // any depth-prepass range drawn
		};

		/** @brief Whether any state class draws the second pass's range a_slot. */
		bool RangeDrawn(const PassFrame& a_frame, std::uint32_t a_slot)
		{
			return std::ranges::any_of(a_frame.classes, [&](const SetClassRanges& a_class) { return a_class.ranges[ClassRangeOfSlot(a_slot)].capacity != 0; });
		}

		/** @brief Records the colour passes: decal depth, main draws and families, then the second pass. */
		void RecordColourExecution(const PassBindings& a_bindings, const PreparedDraws& a_prepared, org::PassRecordContext& a_recording, const MainRecording& a_pass,
			const ColourPasses& a_passes, void* const a_nvCommands)
		{
			const auto& frame = a_pass.frame;
			auto& commands = a_pass.commands;
			auto* stats = a_pass.stats;
			const std::uint32_t statsSlot = a_pass.statsSlot;
			// The recording's own sub-range timestamps need no Vulkan command buffer, so D3D12 records them too. Each range is also a
			// debug label, so a profiler that reads labels (RGP, Nsight) names the colour pass's parts and each draw family. The
			// label costs nothing when labels are off.
			const bool labels = commands.SupportsDebugLabels();
			auto subRange = [&](const char* a_name) {
				static constexpr float kMint[4] = { 0.1f, 0.74f, 0.61f, 1.0f };
				if (labels)
					commands.vt->beginDebugLabel(&commands, kMint, a_name);
				return GpuCounters::PushCommandBufferRange(a_nvCommands, a_name);
			};
			auto endSubRange = [&](bool a_pushed) {
				GpuCounters::PopCommandBufferRange(a_nvCommands, a_pushed);
				if (labels)
					commands.vt->endDebugLabel(&commands);
			};
			const auto& plan = *frame.classPlan;
			const RenderGraph::BufferRef sequencesRef = SceneRenderer::Draws::RecordingBufferRef(a_recording, a_bindings.sequences);
			const auto counts = a_recording.Resolve(a_bindings.classCounts).GetHandle();
			auto beginPass = [&](const rhi::PassBeginInfo& a_begin) {
				commands.BeginPass(a_begin);
				commands.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
				commands.BindLayout(frame.indirect.zLayout);
				PushFrameWords(commands, a_prepared.framePushWords, a_prepared.frameTextures.get(), a_recording.Run());
				commands.SetIndexBuffer(rhi::IndexBufferView{ a_recording.Resolve(a_bindings.pool).GetHandle(), 0, 0, rhi::Format::R16_UInt });
			};
			auto draw = [&](std::uint32_t a_first, rhi::PipelineHandle a_pipeline, std::uint32_t a_countWord, std::uint32_t a_capacity) {
				RecordBucketDraw(commands, PlainColourDraws(frame.indirect), a_pass.sequences, sequencesRef, a_first, a_pipeline, counts, a_countWord, a_capacity);
			};
			auto decalDraws = [&](std::uint32_t a_slot, bool a_depth) {
				for (std::size_t b = 0; b < plan.decals.size(); ++b) {
					const auto& bucket = plan.decals[b];
					if (bucket.group == a_slot + 1)
						draw(bucket.first + bucket.capacity, a_depth ? frame.indirect.plainDepth[bucket.set] : frame.indirect.plainColour[bucket.set], plan.DecalCountWord(b),
							bucket.capacity);
				}
			};
			if (a_passes.anyDecalDepth) {
				const bool part = subRange("cs.dclf.colour.decal-depth");
				beginPass(a_passes.decalDepthBegin);
				for (const auto& range : Extensions::MainRanges().drawn)
					if (range.depthPrepass)
						decalDraws(range.slot, true);
				commands.EndPass();
				endSubRange(part);
			}
			if (stats)
				stats->Start(commands, statsSlot, PassStats::kColour);
			const bool mainPart = subRange("cs.dclf.colour.main");
			beginPass(a_passes.mainBegin);
			if (stats)
				stats->Begin(commands, statsSlot, PassStats::kColour);
			{
				const bool drawPart = subRange("cs.dclf.colour.main-draws");
				// Each bucket is labelled too, by its pipeline's name in the capture's pipelines.csv, so a profile splits the main draws
				// by pipeline. Labels only: no timestamp range of their own.
				static constexpr float kSlate[4] = { 0.45f, 0.55f, 0.75f, 1.0f };
				// The main buckets use the same pulled vertex stage as the Z-prepass, so the EQUAL depth test holds.
				for (std::size_t b = 0; b < plan.main.size(); ++b) {
					const auto& bucket = plan.main[b];
					const auto pipeline = frame.indirect.plainColour[bucket.set];
					if (labels) {
						const auto name = PipelineCensus::Census().NameOf((std::uint64_t(pipeline.index) << 32) | pipeline.generation);
						commands.vt->beginDebugLabel(&commands, kSlate, fmt::format("cs.dclf.colour.bucket {}: {}", b, name.empty() ? std::string("unnamed pipeline") : name).c_str());
					}
					draw(bucket.first, pipeline, plan.MainCountWord(b), bucket.capacity);
					if (labels)
						commands.vt->endDebugLabel(&commands);
				}
				endSubRange(drawPart);
			}
			// A draw family's colour tests EQUAL against its Z-prepass draw, under the Z-prepass layout.
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
				if (a_prepared.families[f].drawn && !Extensions::Resolves(f)) {
					const bool familyPart = subRange(Extensions::DrawFamilies()[f].colourRange.c_str());
					commands.BindLayout(frame.indirect.zLayout);
					PushFrameWords(commands, a_prepared.framePushWords, a_prepared.frameTextures.get(), a_recording.Run());
					RecordFamily(f, a_bindings, a_prepared, a_recording, commands, Api::DrawFamilyPass::Colour);
					endSubRange(familyPart);
				}
			if (stats)
				stats->End(commands, statsSlot, PassStats::kColour);
			commands.EndPass();
			endSubRange(mainPart);
			if (stats)
				stats->Resolve(commands, statsSlot, PassStats::kColour);

			// The second pass draws decals after every opaque draw, in engine order, LESS_EQUAL with the engine's decal bias.
			// Terrain Blending's terrain and no-blend meshes go before the blended group, as that feature replays them.
			if (a_passes.anyDecals) {
				const bool decalPart = subRange("cs.dclf.colour.decals");
				if (stats)
					stats->Start(commands, statsSlot, PassStats::kDecals);
				beginPass(a_passes.decalBegin);
				if (stats)
					stats->Begin(commands, statsSlot, PassStats::kDecals);
				// The ranges are in Extensions::MainRanges order. Terrain groups are unsorted, so their buckets draw in any order.
				// The foliage check reads the targets after this pass. Decals and blended terrain over a tree would count as wrong light.
				if (!FoliageVisibility::Checked())
					for (const auto& range : Extensions::MainRanges().drawn) {
						const bool groupPart = subRange(range.colourRange.c_str());
						if (range.slot < kDecalGroups)
							decalDraws(range.slot, false);
						else
							for (std::size_t b = 0; b < plan.terrain.size(); ++b)
								if (plan.terrain[b].group == range.slot - kDecalGroups + 1)
									draw(plan.terrain[b].first, frame.indirect.plainColour[plan.terrain[b].set], plan.TerrainCountWord(b), plan.terrain[b].capacity);
						endSubRange(groupPart);
					}
				if (stats)
					stats->End(commands, statsSlot, PassStats::kDecals);
				commands.EndPass();
				if (stats)
					stats->Resolve(commands, statsSlot, PassStats::kDecals);
				endSubRange(decalPart);
			}
		}

		/**
		 * @brief The colour segment's draws. The main pass tests EQUAL against the Z-prepass and writes no depth.
		 * Opaque decal depth goes first, so a host fragment under an opaque decal fails EQUAL as with the engine's decal group.
		 */
		void RecordColourDraws(const PassBindings& a_bindings, const PreparedDraws& a_prepared, org::PassRecordContext& a_recording, const MainRecording& a_pass,
			std::array<rhi::ColorAttachment, kColorTargets>& a_colors)
		{
			void* const nvCommands = GpuCounters::CommandBufferRangesActive() ? rhi::vulkan::get_cmd_list(a_pass.commands) : nullptr;
			ColourPasses passes{ .mainBegin = a_pass.begin, .decalBegin = a_pass.begin, .decalDepthBegin = a_pass.begin };
			passes.mainBegin.colors = { a_colors.data(), a_prepared.targetCount };
			passes.mainBegin.debugName = "DCLF main opaque";
			passes.decalBegin.colors = { a_colors.data(), a_prepared.targetCount };
			passes.decalBegin.debugName = "DCLF decals";
			passes.decalDepthBegin.debugName = "DCLF decal depth";  // depth only
			for (const auto& range : Extensions::MainRanges().drawn)
				if (RangeDrawn(a_pass.frame, range.slot)) {
					passes.anyDecals = true;
					passes.anyDecalDepth = passes.anyDecalDepth || range.depthPrepass;
				}
			RecordColourExecution(a_bindings, a_prepared, a_recording, a_pass, passes, nvCommands);
		}
	}

	class MainOpaquePass final : public org::TypedRenderGraphPass<MainOpaquePass, PreparedDraws, PassBindings>
	{
	public:
		// depth records the main depth shape. phaseTwo draws what the rebuilt HZB brought back.
		MainOpaquePass(std::shared_ptr<Resources> a_resources, RenderGraphRuntime::Segment a_segment, bool a_depth, bool a_interior, bool a_phaseTwo = false) :
			resources(std::move(a_resources)), segment(a_segment), depth(a_depth), phaseTwo(a_phaseTwo), interior(a_interior) {}

		PassBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			const std::span<const org::SrvView> noViews{};  // Device-address reads need ordering, not a descriptor.
			PassBindings bindings{};
			// The depth shape attaches only depth.
			if (!depth)
				for (std::uint32_t i = 0; i < resources->targetCount; ++i)
					bindings.targets[i] = a_builder.RenderTarget(resources->native[i]).View();
			bindings.depth = a_builder.DepthReadWrite(resources->nativeDepth).View();
			if (!depth && resources->shadowMask)
				a_builder.ShaderResource(resources->shadowMask, noViews);
			bindings.sequences = a_builder.IndirectArguments(*resources->sequences).Resource();
			if (depth) {
				a_builder.ShaderResource(*resources->sequences, noViews);
				if (resources->scene->vertexStream)
					a_builder.ShaderResource(*resources->scene->vertexStream, noViews);
				bindings.pool = a_builder.IndexBuffer(*resources->pool->indices);
				bindings.bucketCounts = a_builder.IndirectArguments(*resources->zBucketCounts[phaseTwo ? 1 : 0]).Resource();
				if (resources->terrainDepth)
					bindings.terrainDepth = a_builder.DepthReadWrite(resources->terrainDepth).View();
			} else {
				bindings.classCounts = a_builder.IndirectArguments(*resources->classCounts).Resource();
				a_builder.ShaderResource(*resources->sequences, noViews);
				bindings.pool = a_builder.IndexBuffer(*resources->pool->indices);
				if (resources->scene->vertexStream)
					a_builder.ShaderResource(*resources->scene->vertexStream, noViews);
			}
			// The depth shape draws with the depth commit's record, which binds nothing the colour commit adds.
			DeclareFrameBuffers(a_builder, *resources, depth ? FrameRecordKind::Depth : FrameRecordKind::Colour);
			a_builder.ShaderResource(resources->frameConstants, noViews);  // the frame record's slots, by address
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
				if (const auto& family = Extensions::DrawFamilies()[f]; family.taken && (depth || !Extensions::Resolves(f))) {
					Api::DrawFamilyDeclare declare{ .builder = a_builder, .scene = *resources->scene, .view = nullptr, .arguments = std::span(&bindings.familyArguments[f], 1), .indices = &bindings.familyIndices[f], .depth = depth };
					family.contribution.main.declare(declare);
					bindings.familyRows[f] = declare.row;
				}
			// An interior's graph has none of the passes that light pixels from their IDs.
			if (depth && !interior)
				bindings.ids = a_builder.RenderTarget(::RenderGraph::AnchorPasses::TextureOf(*resources->scene->drawIds)).View();
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const
		{
			a_out.push_back(static_cast<std::uint64_t>(segment));
			a_out.push_back(phaseTwo ? 1 : 0);
			// The statistics queries are recorded into the pass, so turning them on or off records it again.
			a_out.push_back(PassStats::Active() ? 1 : 0);
			// Draw family pipelines live in the shape, which the revision does not see.
			static const std::shared_ptr<const void> kNoPipelines;
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
				if (const auto& family = Extensions::DrawFamilies()[f]; family.taken)
					family.contribution.main.revision({ *resources->scene, kNoPipelines }, a_out);
		}

		PreparedDraws Prepare(const PassBindings& a_bindings, const org::PassPrepareContext& a_preparation) const
		{
			PreparedDraws prepared{};
			const auto now = segment;
			auto frame = CurrentFrame(a_preparation, now);
			if (!frame || (!depth && frame->classes.empty()) || !frame->indirect.valid)
				return prepared;
			if (phaseTwo && !depth)
				return prepared;
			prepared.phaseTwo = phaseTwo;
			prepared.zPrepass = depth;
			prepared.stats = PassStats::Active() ? resources->passStats.get() : nullptr;
			prepared.framePushWords = MainFramePushWords(resources->frameConstantsAddress, resources->frameConstantsRef, resources->frameBlocks.get());
			prepared.frameTextures = resources->frameBlocks ? resources->frameBlocks->textures : nullptr;
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
				if (const auto family = static_cast<Api::DrawFamily>(f); FamilySetUp(*resources->scene, family))
					prepared.families[f] = { frame->families[f], a_bindings.familyRows[f] };
			prepared.ids = depth && HasIdTarget(a_preparation, a_bindings.ids);
			for (std::size_t f = 0; depth && f < Extensions::kDrawFamilies; ++f)
				if (Extensions::Resolves(f) && !prepared.ids)
					prepared.families[f] = {};
			prepared.frame = std::move(frame);
			prepared.targetCount = resources->targetCount;
			if (prepared.zPrepass && resources->terrainDepth)
				prepared.terrainDepth = true;
			return prepared;
		}

		static void Record(const PassBindings& a_bindings, const PreparedDraws& a_prepared, org::PassRecordContext& a_recording)
		{
			if (!a_prepared.frame)
				return;
			const auto& frame = *a_prepared.frame;
			auto& commands = a_recording.Commands();
			commands.SetDescriptorHeaps(frame.resourceHeap, frame.samplerHeap);
			const bool zPrepass = a_prepared.zPrepass;
			if (a_prepared.phaseTwo && !zPrepass)
				return;
			const auto sequences = a_recording.Resolve(a_bindings.sequences).GetHandle();
			rhi::PassBeginInfo begin{};
			begin.width = frame.width;
			begin.height = frame.height;
			begin.minDepth = frame.minDepth;
			begin.maxDepth = frame.maxDepth;

			// The Z-prepass draws inside the depth pass, so everything after sees DCLF's objects in depth.
			auto depth = LoadedDepth(a_recording, a_bindings.depth);
			begin.depth = &depth;
			begin.debugName = "DCLF depth";
			const MainRecording pass{ frame, commands, sequences, begin, depth, a_prepared.stats,
				a_prepared.stats ? a_prepared.stats->RangeOf(a_recording.Run()) : UINT32_MAX };
			if (zPrepass) {
				RecordDepthDraws(a_bindings, a_prepared, a_recording, pass);
				return;
			}
			auto colors = LoadedColours(a_recording, a_bindings.targets, a_prepared.targetCount);
			RecordColourDraws(a_bindings, a_prepared, a_recording, pass, colors);
		}

	private:
		std::shared_ptr<Resources> resources;
		RenderGraphRuntime::Segment segment;
		bool depth = false;
		bool phaseTwo = false;
		bool interior = false;
	};
}

namespace DCLF::Features::MainView
{
	namespace
	{
		// Whether a_context's epoch records the main depth shape. Searched at graph build.
		bool DepthShape(const Api::PassContext& a_context)
		{
			const std::uint32_t row = Draws::EpochById(a_context.epochId);
			return row != Draws::kNoEpoch && Draws::EpochTraitsOf(row).index == static_cast<std::uint32_t>(Api::MainShape::Depth);
		}

		std::shared_ptr<org::RenderPass> MainDraws(const Api::PassContext& a_context)
		{
			return std::make_shared<Draws::MainOpaquePass>(a_context.Main(), a_context.segment, DepthShape(a_context), a_context.Interior());
		}

		std::shared_ptr<org::RenderPass> DepthDrawPhaseTwo(const Api::PassContext& a_context)
		{
			return a_context.PhaseTwo() ? std::make_shared<Draws::MainOpaquePass>(a_context.Main(), a_context.segment, DepthShape(a_context), a_context.Interior(), true) : nullptr;
		}
	}

	void RegisterPasses(Api::InstallContext& a_context)
	{
		a_context.RegisterPass({ .key = "main-view.z.depth", .passName = "cs.dclf.z.depth", .kind = Api::PassKind::Render, .make = &MainDraws });
		a_context.RegisterPass({ .key = "main-view.depth-phase2", .passName = "cs.dclf.depth-phase2", .kind = Api::PassKind::Render, .make = &DepthDrawPhaseTwo });
		a_context.RegisterPass({ .key = "main-view.colour", .passName = "cs.dclf.main-opaque", .kind = Api::PassKind::Render, .make = &MainDraws });
	}
}
