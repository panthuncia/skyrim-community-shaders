// The decal buckets' sort for the colour epoch, and the frame slot addresses that draw passes outside IndirectDraws push.

#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Passes/PassesInternal.h"

#include <Render/PassBuilders.h>

namespace SceneRenderer::Draws
{
	/*
	 * The colour BuildDraws appends visible decals with their sort key to their bucket's staging half. The pass ranks each bucket
	 * by engine ordinal into its sorted half, which the bucket's plain draw reads.
	 */
	namespace
	{
		struct DecalSortBindings
		{
			org::DeclaredViewToken sequences, count;
		};

		// A dispatch per bucket.
		struct DecalSortFrame
		{
			std::shared_ptr<const ComputeProgram> program;
			std::vector<ForwardSortConstants> constants;
		};

		class DecalSortPass final : public org::TypedRenderGraphPass<DecalSortPass, DecalSortFrame, DecalSortBindings>
		{
		public:
			explicit DecalSortPass(std::shared_ptr<Resources> a_resources) :
				resources(std::move(a_resources)) {}

			DecalSortBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				return { a_builder.UnorderedAccess(*resources->sequences).View(), a_builder.ShaderResource(*resources->plainCounts).View() };
			}

			void Revision(std::vector<std::uint64_t>&) const {}

			DecalSortFrame Prepare(const DecalSortBindings&, const org::PassPrepareContext& a_preparation) const
			{
				DecalSortFrame prepared{};
				const auto frame = CurrentFrame(a_preparation, RenderGraphRuntime::Segment::MainOpaque);
				if (!frame || !frame->plainPlan || !BuildsDraws(a_preparation, *resources, RenderGraphRuntime::Segment::MainOpaque))
					return prepared;
				prepared.program = resources->forwardSort;
				const auto& plan = *frame->plainPlan;
				for (std::size_t b = 0; b < plan.decals.size(); ++b) {
					const auto& bucket = plan.decals[b];
					if (!bucket.capacity)
						continue;
					ForwardSortConstants constants{};
					constants.stagingBase = bucket.first;
					constants.capacity = bucket.capacity;
					constants.sequenceStride = static_cast<std::uint32_t>(sizeof(DrawSequence));
					constants.countOffset = plan.DecalCountWord(b) * static_cast<std::uint32_t>(sizeof(std::uint32_t));
					prepared.constants.push_back(constants);
				}
				return prepared;
			}

			static void Record(const DecalSortBindings& a_bindings, const DecalSortFrame& a_frame, org::PassRecordContext& a_recording)
			{
				if (!a_frame.program || a_frame.constants.empty())
					return;
				const std::uint32_t sequencesIndex = a_recording.Index(a_bindings.sequences);
				const std::uint32_t countIndex = a_recording.Index(a_bindings.count);
				for (auto constants : a_frame.constants) {
					constants.sequencesIndex = sequencesIndex;
					constants.countIndex = countIndex;
					// Full capacity. Threads past the count return.
					RecordDispatch(a_recording, *a_frame.program, constants, (constants.capacity + kForwardSortGroup - 1) / kForwardSortGroup);
				}
			}

		private:
			std::shared_ptr<Resources> resources;
		};
	}

	std::shared_ptr<org::RenderPass> MakeDecalSortPass(std::shared_ptr<Resources> a_resources)
	{
		return std::make_shared<DecalSortPass>(std::move(a_resources));
	}

	std::array<std::uint32_t, kFramePushWords> MainFramePushWords(std::uint64_t a_frameConstants, RenderGraph::BufferRef a_frameConstantsRef, const FrameBlockViews* a_blocks)
	{
		return FramePushWords(a_frameConstants, a_frameConstantsRef, a_blocks ? a_blocks->TableBase(0) : 0u);
	}

	void MainShadowLayoutPush(std::uint64_t a_frameConstants, RenderGraph::BufferRef a_frameConstantsRef, std::uint32_t (&a_out)[kShadowPushWords])
	{
		auto split = [](std::uint32_t* a_words, std::uint64_t a_value) {
			a_words[0] = static_cast<std::uint32_t>(a_value);
			a_words[1] = static_cast<std::uint32_t>(a_value >> 32);
		};
		const std::uint64_t constants = a_frameConstants;
		split(a_out + kShadowPushFrameRecord, constants + std::uint64_t(kFrameSlotRecord) * kFrameSlotBytes);
		const RenderGraph::BufferRef recordRef = a_frameConstantsRef + std::uint64_t(kFrameSlotRecord) * kFrameSlotBytes;
		a_out[kShadowPushFrameRecordRef] = recordRef.viewSlot;
		a_out[kShadowPushFrameRecordRef + 1] = recordRef.byteOffset;
		split(a_out + kShadowPushViewBlock, constants + FrameSlotOffset(false, 0));
		split(a_out + kShadowPushPerFrame, constants + FrameSlotOffset(false, kPerFrameVertexRegister));
		split(a_out + kShadowPushZeros, constants + std::uint64_t(kFrameSlotSharedLight) * kFrameSlotBytes);
		split(a_out + kShadowPushSharedData, constants + FrameSlotOffset(false, kSharedDataRegister));
		split(a_out + kShadowPushFeatureData, constants + FrameSlotOffset(false, kFeatureDataRegister));
	}

	void MainShadowLayoutViews(RenderGraph::BufferRef a_frameConstantsRef, const FrameBlockViews& a_blocks, std::uint32_t (&a_out)[kShadowPushWords])
	{
		auto ref = [&](std::uint32_t a_word, RenderGraph::BufferRef a_ref) {
			a_out[a_word] = a_ref.viewSlot;
			a_out[a_word + 1] = a_ref.byteOffset;
		};
		ref(kShadowPushViewBlock, a_frameConstantsRef + FrameSlotOffset(false, 0));
		ref(kShadowPushPerFrame, a_frameConstantsRef + FrameSlotOffset(false, kPerFrameVertexRegister));
		ref(kShadowPushZeros, a_frameConstantsRef + std::uint64_t(kFrameSlotSharedLight) * kFrameSlotBytes);
		auto view = [&](std::uint32_t a_word, std::uint32_t a_register) {
			a_out[a_word] = a_blocks.indices[FrameBlockOrdinal(false, a_register)];
			a_out[a_word + 1] = 0;
		};
		view(kShadowPushSharedData, kSharedDataRegister);
		view(kShadowPushFeatureData, kFeatureDataRegister);
		a_out[kShadowPushRecordView] = a_blocks.TableBase(0) + kFrameTableRecord;
	}

	std::uint64_t LodFadeFrameAddress(std::uint64_t a_frameConstants)
	{
		return a_frameConstants + std::uint64_t(kFrameSlotLighting) * kFrameSlotBytes + sizeof(FrameLighting);
	}
}
