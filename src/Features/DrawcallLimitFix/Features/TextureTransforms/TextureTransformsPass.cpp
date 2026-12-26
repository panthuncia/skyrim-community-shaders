// The texture transforms' pass, first in the depth segment. It copies the installed payload's animated material rows into the frame's
// copy, then stores this frame's TexcoordOffset and frame variables into that copy. The installed rows are only read.

// Main/Resources.h first, because volk must precede every Vulkan header.
#include "Features/DrawcallLimitFix/Features/TextureTransforms/TextureTransforms.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Passes/DrawHelpers.h"
#include "SceneRenderer/Render/Revision/Shapes.h"

#include "RenderGraph/BufferRefs.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <rhi.h>

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Gpu/SetupPrograms.h"
#include <cstdint>

#include <memory>
#include <vector>

namespace SceneRenderer::Draws
{
	namespace
	{
		// Two fixed dispatches: the copy (phase 0), then the stores (phase 1).
		constexpr const char* kShader = "DrawcallLimitFix/Features/TextureTransforms/TextureTransformsCS.hlsl";
		struct Constants
		{
			std::uint32_t latchIndex = 0, latchOffset = 0;
			std::uint32_t phase = 0;
			std::uint32_t threads = 0;
		};
		static_assert(sizeof(Constants) == 16);
		constexpr std::uint32_t kConstantWords = sizeof(Constants) / 4;
		constexpr std::uint32_t kGroupThreads = 64;  // TextureTransformsCS's numthreads
		// A thread waits for each word it loads, so the copy of the rows, a few MB, needs many threads. The entries are few.
		constexpr std::uint32_t kCopyGroups = 512, kEntryGroups = 32;
	}

	struct TextureTransformsBindings
	{
		RenderGraph::DeclaredRefs copy;  // the frame's copy it writes, with the ref the main-rows latches carry (animatedRows)
	};

	struct TextureTransformsPrepared
	{
		std::shared_ptr<const ComputeProgram> program;
		std::shared_ptr<const org::LatchBlock> latch;
	};

	/**
	 * @brief Copies the animated material rows into the frame's copy, then stores the frame's values, which DCLF's draws then read.
	 * The draws declare the copy with the other row sets they read, so the graph orders them after this pass. The pass places a barrier
	 * only between its own two dispatches.
	 */
	class TextureTransformsPass final : public org::TypedRenderGraphPass<TextureTransformsPass, TextureTransformsPrepared, TextureTransformsBindings>
	{
	public:
		TextureTransformsPass(std::shared_ptr<Resources> a_resources, std::shared_ptr<const ComputeProgram> a_program, RenderGraphRuntime::Segment a_segment) :
			resources(std::move(a_resources)), program(std::move(a_program)), segment(a_segment) {}

		TextureTransformsBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			TextureTransformsBindings bindings;
			FrameValues::Get().DeclareRowSetWrite(a_builder, ::DCLF::Features::TextureTransforms::CopyPool(), FrameValues::kReadRowSets, bindings.copy);
			DeclarePayloadReads(a_builder);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>&) const {}

		TextureTransformsPrepared Prepare(const TextureTransformsBindings& a_bindings, [[maybe_unused]] const org::PassPrepareContext& a_preparation) const
		{
			TextureTransformsPrepared prepared{};
			const auto frame = CurrentFrame(a_preparation, segment);
			if (!program || !frame || !frame->latch || !BuildsDraws(a_preparation, *resources, segment))
				return prepared;
			RenderGraph::CheckDeclaredRefs(a_bindings.copy, a_preparation, "cs.dclf.z.texture-transforms");
			prepared.program = program;
			prepared.latch = frame->latch;
			return prepared;
		}

		static void Record(const TextureTransformsBindings&, const TextureTransformsPrepared& a_frame, org::PassRecordContext& a_recording)
		{
			RecordApply(a_recording, a_frame);
		}

		static void RecordApply(org::PassRecordContext& a_recording, const TextureTransformsPrepared& a_frame)
		{
			if (!a_frame.program || !a_frame.latch)
				return;
			Constants constants{};
			SetLatchWords(constants, *a_frame.latch, a_recording.Run());
			auto& commands = a_recording.Commands();
			const rhi::GlobalBarrier global = rhi::FullMemoryBarrier();
			const rhi::BarrierBatch batch{ {}, {}, { &global, 1 } };
			// Copy every animated row before storing any entry, because an entry's row may belong to another group.
			constants.phase = 0;
			constants.threads = kCopyGroups * kGroupThreads;
			RecordDispatch(a_recording, *a_frame.program, constants, kCopyGroups);
			commands.Barriers(batch);
			constants.phase = 1;
			constants.threads = kEntryGroups * kGroupThreads;
			RecordDispatch(a_recording, *a_frame.program, constants, kEntryGroups);
			// Draws that bind a row of the copy read it as a constant buffer, and the graph's barrier for its readers names only shader reads.
			if (::RenderGraph::Backend::BoundDrawRows())
				commands.Barriers(batch);
		}

	private:
		std::shared_ptr<Resources> resources;
		std::shared_ptr<const ComputeProgram> program;
		RenderGraphRuntime::Segment segment;
	};
}

namespace DCLF::Features::TextureTransforms
{
	namespace
	{
		const SetupPrograms::Compute kProgram{ "DCLF texture transforms", [] {
												  return ComputeProgram::Desc{ .source = Draws::kShader, .constantWords = Draws::kConstantWords };
											  } };

		std::shared_ptr<const void> Setup(const Api::PassSetup&)
		{
			return kProgram.Get();
		}

		std::shared_ptr<org::RenderPass> MakePass(const Api::PassContext& a_context)
		{
			return std::make_shared<Draws::TextureTransformsPass>(a_context.Main(), a_context.State<ComputeProgram>(), a_context.segment);
		}
	}

	void RegisterPass(Api::InstallContext& a_context)
	{
		// The depth latch's stage word names the row set's rows. 0 means no producer this frame, and the shader writes nothing.
		a_context.RegisterPass({ .key = "texture-transforms.apply", .passName = "cs.dclf.z.texture-transforms", .make = &MakePass, .setup = &Setup, .latchWord = &RowsIndex, .animatedRows = &AnimatedRowsAddress, .cpuPipeline = true });
	}
}
