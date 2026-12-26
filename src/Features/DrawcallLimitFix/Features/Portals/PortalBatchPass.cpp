#include "Features/DrawcallLimitFix/Features/Portals/PortalBatch.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/LinearDispatch.h"
#include "SceneRenderer/Extensions/CullInputs.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Payload/Latched.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Render/Revision/Shapes.h"

#include <Render/PassBuilders.h>

namespace DCLF::Features::Portals
{
	namespace
	{
		struct Constants
		{
			std::uint32_t queries, results, queryCount;
			std::uint32_t latchIndex, latchOffset;  // the depth latch, whose portalProgramsIndex names the programs
			std::uint32_t padding[3];
		};
		static_assert(sizeof(Constants) == 32);
		constexpr std::uint32_t kConstantWords = sizeof(Constants) / 4;
		struct Bindings
		{
			org::DeclaredViewToken queries, results;
		};
		struct Prepared
		{
			std::shared_ptr<const Portals::Batch> batch;
			std::shared_ptr<const org::LatchBlock> latch;
			Constants constants{};
		};

		class BatchPass final : public org::TypedRenderGraphPass<BatchPass, Prepared, Bindings>
		{
		public:
			BatchPass(std::shared_ptr<Draws::Resources> a_resources, std::shared_ptr<const Batch> a_batch, RenderGraphRuntime::Segment a_segment) :
				resources(std::move(a_resources)), batch(std::move(a_batch)), segment(a_segment) {}

			Bindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(Draws::AsyncComputeQueue());
				const auto& b = *batch;
				Bindings bindings{};
				bindings.queries = a_builder.ShaderResource(*b.queries).View();
				bindings.results = a_builder.UnorderedAccess(*b.results).View();
				// The programs are declared through their late-bound buffer, because the pass may run on the compute queue and the depth commit's
				// upload fills the backing in this execution.
				Extensions::DeclareCullBindingPublications(a_builder, *resources->scene, { Api::CullBindingSlot::Programs });
				return bindings;
			}

			// Opts into kept-recording reuse. Record depends on nothing beyond its bindings and the prepared constants.
			void Revision(std::vector<std::uint64_t>&) const {}

			Prepared Prepare(const Bindings&, const org::PassPrepareContext& a_preparation) const
			{
				Prepared prepared{};
				const auto frame = Draws::CurrentFrame(a_preparation, segment);
				if (!frame || !frame->latch)
					return prepared;
				prepared.batch = batch;
				prepared.latch = frame->latch;
				prepared.constants.queryCount = static_cast<std::uint32_t>(Draws::NamedUnitsOf(a_preparation, batch->queries));
				return prepared;
			}

			static void Record(const Bindings& a_bindings, const Prepared& a_prepared, org::PassRecordContext& a_recording)
			{
				if (!a_prepared.batch)
					return;
				auto c = a_prepared.constants;
				const auto shape = ::RenderGraph::LinearGroups((c.queryCount + 63) / 64);
				if (!shape.x)
					return;
				c.queries = a_recording.Index(a_bindings.queries);
				c.results = a_recording.Index(a_bindings.results);
				Draws::SetLatchWords(c, *a_prepared.latch, a_recording.Run());
				const auto& program = *a_prepared.batch->program;
				auto& commands = a_recording.Commands();
				commands.BindLayout(program.Layout(a_recording));
				commands.BindPipeline(program.Pipeline(a_recording));
				commands.PushConstants(rhi::ShaderStage::Compute, 0, 0, 0, kConstantWords, reinterpret_cast<const std::uint32_t*>(&c));
				commands.Dispatch(shape.x, shape.y, 1);
			}

		private:
			std::shared_ptr<Draws::Resources> resources;
			std::shared_ptr<const Batch> batch;
			RenderGraphRuntime::Segment segment;
		};
	}

	std::shared_ptr<org::RenderPass> MakeBatchPass(std::shared_ptr<Draws::Resources> a_resources, std::shared_ptr<const Batch> a_batch,
		RenderGraphRuntime::Segment a_segment)
	{
		if (!a_batch)
			return nullptr;
		return std::make_shared<BatchPass>(std::move(a_resources), std::move(a_batch), a_segment);
	}
}
