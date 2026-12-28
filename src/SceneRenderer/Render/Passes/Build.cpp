// The main view's culling: BuildDraws (both phases).

#include "RenderGraph/LinearDispatch.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Passes/PassesInternal.h"

#include <Render/PassBuilders.h>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

namespace SceneRenderer::Draws
{
	struct BuildDrawsBindings
	{
		org::DeclaredViewToken sequences, count, hzb, visibility, frustum;
		org::DeclaredViewToken memberQueries, memberResults;
		org::DeclaredViewToken fadeRoots;
		org::DeclaredViewToken bucketCounts, poolFirsts;        // the depth segment's buckets and the pool's firsts
		org::DeclaredViewToken rootPrograms;                    // each root's portal program, for the main member queries
		org::DeclaredViewToken plainCounts;                     // colour segment
		org::DeclaredViewToken objectGates;                     // colour segment, the objects' strict-light gates
		org::DeclaredViewToken retests, retestDispatch;         // phase 1 appends to the list, phase 2 reads it
		org::DeclaredViewToken foliageRecords, foliageNumbers;  // the main view's foliage IDs
		org::ResourceBindingToken retestArguments;              // phase 2's dispatch as ExecuteIndirect arguments
	};

	namespace
	{
		static_assert(std::is_trivially_copyable_v<BuildDrawsConstants> && sizeof(BuildDrawsConstants) == kBuildDrawsConstantWords * sizeof(std::uint32_t));

		/** @brief The constants' words that the recording fills with declared views' bindless indices for the frame it records. */
		class ViewIndexWords
		{
		public:
			/** @brief Has the recording fill a_field with a_view's index. A later Set of the same word replaces it. */
			void Set(const BuildDrawsConstants& a_constants, const std::uint32_t& a_field, const org::DeclaredViewToken& a_view)
			{
				const auto word = static_cast<std::uint32_t>(
					(reinterpret_cast<const std::byte*>(&a_field) - reinterpret_cast<const std::byte*>(&a_constants)) / sizeof(std::uint32_t));
				for (auto& entry : entries)
					if (entry.word == word) {
						entry.view = a_view;
						return;
					}
				entries.push_back({ word, a_view });
			}

			/** @brief a_constants with every Set word filled from a_recording's views. */
			BuildDrawsConstants Apply(BuildDrawsConstants a_constants, const org::PassRecordContext& a_recording) const
			{
				std::array<std::uint32_t, kBuildDrawsConstantWords> words{};
				std::memcpy(words.data(), &a_constants, sizeof(a_constants));
				for (const auto& entry : entries)
					words[entry.word] = a_recording.Index(entry.view);
				std::memcpy(&a_constants, words.data(), sizeof(a_constants));
				return a_constants;
			}

		private:
			struct Entry
			{
				std::uint32_t word = 0;
				org::DeclaredViewToken view;
			};
			std::vector<Entry> entries;
		};
	}

	struct BuildDrawsFrame
	{
		std::shared_ptr<const ComputeProgram> program, clearQueries;
		std::uint32_t queryGroups = 0;
		BuildDrawsConstants constants{};
		ViewIndexWords views;
		std::shared_ptr<const org::LatchBlock> latch;
		rhi::CommandSignatureHandle signature{};
		// Phase 2 over the retest list is dispatched from phase 1's groups, not the latch's.
		bool retestIndirect = false;
	};

	void RecordLatchedDispatch(BuildDrawsConstants a_constants, const org::LatchBlock& a_latch,
		rhi::CommandSignatureHandle a_signature, std::uint32_t a_latchOffset, org::PassRecordContext& a_recording)
	{
		auto& commands = a_recording.Commands();
		const auto region = a_latch.At(a_recording.Run());
		const std::uint64_t offset = region.offset + a_latchOffset;
		a_constants.latchIndex = region.srvIndex;
		a_constants.latchOffset = static_cast<std::uint32_t>(offset);
		commands.PushConstants(rhi::ShaderStage::Compute, 0, 0, 0, kBuildDrawsConstantWords, reinterpret_cast<const std::uint32_t*>(&a_constants));
		commands.ExecuteIndirect(a_signature, region.buffer->GetAPIResource().GetHandle(), offset, {}, 0, 1);
	}

	// Writes this frame's draw sequences and their count from the draw inputs.
	class BuildDrawsPass final : public org::TypedRenderGraphPass<BuildDrawsPass, BuildDrawsFrame, BuildDrawsBindings>
	{
	public:
		BuildDrawsPass(std::shared_ptr<Resources> a_resources, const GraphConditions& a_conditions, RenderGraphRuntime::Segment a_segment, std::uint32_t a_phase = 0,
			bool a_queries = false) :
			resources(std::move(a_resources)), conditions(a_conditions), segment(a_segment), fixedPhase(a_phase), queries(a_queries) {}

		BuildDrawsBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			BuildDrawsBindings bindings{};
			if (queries) {
				const auto bind = [&](Api::CullBindingSlot slot, bool writable) {
					const auto& buffer = Extensions::CullBindingBuffer(slot, *resources->scene);
					return buffer ? (writable ? a_builder.UnorderedAccess(*buffer).View() : a_builder.ShaderResource(*buffer).View()) : org::DeclaredViewToken{};
				};
				bindings.memberQueries = bind(Api::CullBindingSlot::MemberQueries, true);
				bindings.rootPrograms = bind(Api::CullBindingSlot::RootPrograms, false);
				// Declared through their late-bound buffers so the copies that fill them come first, whatever queue this pass runs on.
				Extensions::DeclareCullBindingPublications(a_builder, *resources->scene,
					{ Api::CullBindingSlot::Programs, Api::CullBindingSlot::LightContexts, Api::CullBindingSlot::StrictGates });
				FrameValues::Get().DeclareReads(a_builder, FrameValues::kReadPlacements);
				DeclarePayloadReads(a_builder);
				return bindings;
			}
			// Declared through late-bound buffers, as above.
			Extensions::DeclareCullBindingPublications(a_builder, *resources->scene, { Api::CullBindingSlot::LightContexts, Api::CullBindingSlot::StrictGates });
			FrameValues::Get().DeclareReads(a_builder, FrameValues::kReadPlacements | FrameValues::kReadRowSets);
			if (const auto& results = Extensions::CullBindingBuffer(Api::CullBindingSlot::MemberResults, *resources->scene); results && segment == RenderGraphRuntime::Segment::ZPrepass && fixedPhase != 2)
				bindings.memberResults = a_builder.ShaderResource(*results).View();

			// No recording binds the installed payload's parts, so they are declared through their late-bound buffers.
			DeclarePayloadReads(a_builder);
			bindings.sequences = a_builder.UnorderedAccess(*resources->sequences).View();
			bindings.count = a_builder.UnorderedAccess(resources->count).View();
			bindings.visibility = a_builder.UnorderedAccess(*resources->visibility).View();
			if (resources->frustum)
				bindings.frustum = a_builder.UnorderedAccess(*resources->frustum).View();
			// Every phase reads the fade roots' static rows. Last frame's FadeStateCS states are undeclared since nothing this frame writes them.
			if (const auto& roots = Extensions::CullBindingBuffer(Api::CullBindingSlot::RootRows, *resources->scene))
				bindings.fadeRoots = a_builder.ShaderResource(*roots).View();
			// Phase 1 sees last frame's HZB and phase 2 this frame's. Same resource, ordered by their place around the rebuild.
			if (resources->hzb)
				bindings.hzb = a_builder.ShaderResource(resources->hzb).View();
			if (segment == RenderGraphRuntime::Segment::ZPrepass && resources->pool) {
				bindings.bucketCounts = a_builder.UnorderedAccess(*resources->zBucketCounts[fixedPhase == 2 ? 1 : 0]).View();
				bindings.poolFirsts = a_builder.ShaderResource(*resources->pool->firsts).View();
			}
			if (segment == RenderGraphRuntime::Segment::ZPrepass && resources->retests && resources->retestDispatch) {
				if (fixedPhase == 2) {
					bindings.retests = a_builder.ShaderResource(*resources->retests).View();
					bindings.retestArguments = a_builder.IndirectArguments(resources->retestDispatch);
				} else {
					bindings.retests = a_builder.UnorderedAccess(*resources->retests).View();
					bindings.retestDispatch = a_builder.UnorderedAccess(resources->retestDispatch).View();
				}
			}
			// The colour draws are pooled too, and append through their buckets' counts.
			if (segment == RenderGraphRuntime::Segment::MainOpaque && resources->pool)
				bindings.poolFirsts = a_builder.ShaderResource(*resources->pool->firsts).View();
			if (segment == RenderGraphRuntime::Segment::MainOpaque && resources->plainCounts)
				bindings.plainCounts = a_builder.UnorderedAccess(*resources->plainCounts).View();
			if (segment == RenderGraphRuntime::Segment::MainOpaque)
				if (const auto& gates = Extensions::CullBindingBuffer(Api::CullBindingSlot::ObjectGates, *resources->scene))
					bindings.objectGates = a_builder.ShaderResource(*gates).View();
			if (const auto& foliage = resources->scene->foliage; foliage && !conditions.interior) {
				bindings.foliageRecords = a_builder.UnorderedAccess(org::ResourceResolverAndRange(*foliage->records->BufferVersions())).View();
				bindings.foliageNumbers = a_builder.UnorderedAccess(*foliage->numbers).View();
			}
			return bindings;
		}

		// The shape and buffer versions come from the revision.
		void Revision(std::vector<std::uint64_t>& a_out) const
		{
			a_out.push_back(static_cast<std::uint64_t>(segment));
			a_out.push_back(fixedPhase);
			a_out.push_back(queries);
		}

		BuildDrawsFrame Prepare(const BuildDrawsBindings& a_bindings, [[maybe_unused]] const org::PassPrepareContext& a_preparation) const
		{
			BuildDrawsFrame prepared{};
			const auto now = segment;
			const auto frame = CurrentFrame(a_preparation, now);
			if (!frame || !resources->buildDraws || !frame->latch || !resources->dispatchSignature)
				return prepared;
			const std::uint32_t phase = Phase(now);
			// Phase 2 belongs to the depth segment only.
			if (fixedPhase == 2 && now != RenderGraphRuntime::Segment::ZPrepass)
				return prepared;
			prepared.program = resources->buildDraws;
			prepared.latch = frame->latch;
			prepared.signature = resources->dispatchSignature->GetHandle();
			auto& constants = prepared.constants;
			auto& views = prepared.views;
			if (queries) {
				if (!a_bindings.memberQueries.layout)
					return {};
				prepared.program = resources->preparePortalQueries;
				prepared.clearQueries = resources->clearPortalQueries;
				prepared.signature = resources->portalQuerySignature->GetHandle();
				constants.phaseBits = 1u << 4;
				views.Set(constants, constants.memberQueriesIndex, a_bindings.memberQueries);
				const auto capacity = NamedUnitsOf(a_preparation, Extensions::CullBindingBuffer(Api::CullBindingSlot::MemberQueries, *resources->scene));
				prepared.queryGroups = static_cast<std::uint32_t>((capacity + 63) / 64);
				if (RootRowsCurrent(*resources->scene) && a_bindings.rootPrograms.layout)
					views.Set(constants, constants.rootProgramsIndex, a_bindings.rootPrograms);
				return prepared;
			}
			if (phase == 1 && a_bindings.memberResults.layout)
				views.Set(constants, constants.memberResultsIndex, a_bindings.memberResults);

			views.Set(constants, constants.sequencesIndex, a_bindings.sequences);
			views.Set(constants, constants.countIndex, a_bindings.count);
			SetRowStrides(constants);
			constants.phaseBits = (phase & 0xFu) << 4;
			views.Set(constants, constants.visibilityIndex, a_bindings.visibility);
			// Only depth phase 1 tests every candidate's frustum, so only it stamps.
			if (resources->frustum && phase == 1)
				views.Set(constants, constants.frustumIndex, a_bindings.frustum);
			const bool rootRows = RootRowsCurrent(*resources->scene);
			if (rootRows) {
				views.Set(constants, constants.fadeRootsIndex, a_bindings.fadeRoots);
			}
			const bool occlusion = Draws::OcclusionTested(conditions, *resources, *frame);
			if (occlusion) {
				views.Set(constants, constants.hzbIndex, a_bindings.hzb);
				constants.hzbSizePacked = (resources->hzbWidth & 0xFFFF) | (resources->hzbHeight << 16);
				constants.hzbMips = resources->hzbMips;
			}
			// Both phases decide this from the same shape, so phase 2 never reads a list phase 1 did not fill.
			// Without it, phase 2 runs over every input from the latch's dispatch.
			if (occlusion && now == RenderGraphRuntime::Segment::ZPrepass && a_bindings.retests.layout) {
				if (phase == 2) {
					views.Set(constants, constants.retestsIndex, a_bindings.retests);
					prepared.retestIndirect = true;
				} else if (a_bindings.retestDispatch.layout) {
					views.Set(constants, constants.retestsIndex, a_bindings.retests);
					views.Set(constants, constants.retestDispatchIndex, a_bindings.retestDispatch);
				}
			}
			if (now == RenderGraphRuntime::Segment::ZPrepass && resources->pool) {
				views.Set(constants, constants.bucketCountsIndex, a_bindings.bucketCounts);
				views.Set(constants, constants.poolFirstsIndex, a_bindings.poolFirsts);
			}
			// Without them the foliage is drawn as every other object.
			if (HasFoliageBuffers(a_preparation, a_bindings.foliageRecords)) {
				views.Set(constants, constants.memberClaimsIndex, a_bindings.foliageRecords);
				views.Set(constants, constants.memberQueriesIndex, a_bindings.foliageNumbers);
				constants.foliagePoseGroups = static_cast<std::uint32_t>(NamedUnitsOf(a_preparation, resources->scene->foliage->posed));
			}
			constants.decalStride = frame->sequenceDecals;
			if (now == RenderGraphRuntime::Segment::MainOpaque && resources->plainCounts)
				views.Set(constants, constants.plainCountsIndex, a_bindings.plainCounts);
			if (now == RenderGraphRuntime::Segment::MainOpaque && a_bindings.objectGates.layout)
				views.Set(constants, constants.objectGatesIndex, a_bindings.objectGates);
			if (now == RenderGraphRuntime::Segment::MainOpaque && resources->pool)
				views.Set(constants, constants.poolFirstsIndex, a_bindings.poolFirsts);
			return prepared;
		}

		static void Record(const BuildDrawsBindings& a_bindings, const BuildDrawsFrame& a_frame, org::PassRecordContext& a_recording)
		{
			if (!a_frame.program || !a_frame.latch)
				return;
			auto& commands = a_recording.Commands();
			const auto viewed = a_frame.views.Apply(a_frame.constants, a_recording);
			if (a_frame.clearQueries) {
				auto constants = viewed;
				SetLatchWords(constants, *a_frame.latch, a_recording.Run());
				commands.BindLayout(a_frame.clearQueries->Layout(a_recording));
				commands.BindPipeline(a_frame.clearQueries->Pipeline(a_recording));
				commands.PushConstants(rhi::ShaderStage::Compute, 0, 0, 0, kBuildDrawsConstantWords, reinterpret_cast<const std::uint32_t*>(&constants));
				const auto grid = ::RenderGraph::LinearGroups(a_frame.queryGroups);
				commands.Dispatch(grid.x, grid.y, 1);
				const auto barrier = rhi::FullMemoryBarrier();
				commands.Barriers(rhi::BarrierBatch{ {}, {}, { &barrier, 1 } });
			}

			commands.BindLayout(a_frame.program->Layout(a_recording));
			commands.BindPipeline(a_frame.program->Pipeline(a_recording));
			if (a_frame.retestIndirect) {
				auto constants = viewed;
				SetLatchWords(constants, *a_frame.latch, a_recording.Run());
				commands.PushConstants(rhi::ShaderStage::Compute, 0, 0, 0, kBuildDrawsConstantWords, reinterpret_cast<const std::uint32_t*>(&constants));
				commands.ExecuteIndirect(a_frame.signature, a_recording.Resolve(a_bindings.retestArguments).GetHandle(), 0, {}, 0, 1);
				return;
			}
			RecordLatchedDispatch(viewed, *a_frame.latch, a_frame.signature, 0, a_recording);
		}

		std::uint32_t Phase(RenderGraphRuntime::Segment a_segment) const
		{
			if (fixedPhase)
				return fixedPhase;
			return a_segment == RenderGraphRuntime::Segment::ZPrepass ? 1u : 3u;
		}

	private:
		std::shared_ptr<Resources> resources;
		GraphConditions conditions;  // the build's
		RenderGraphRuntime::Segment segment;
		std::uint32_t fixedPhase = 0;
		bool queries = false;
	};

	std::shared_ptr<org::RenderPass> MakeBuildDrawsPass(std::shared_ptr<Resources> a_resources, const GraphConditions& a_conditions, RenderGraphRuntime::Segment a_segment,
		std::uint32_t a_phase, bool a_queries)
	{
		return std::make_shared<BuildDrawsPass>(std::move(a_resources), a_conditions, a_segment, a_phase, a_queries);
	}
}
