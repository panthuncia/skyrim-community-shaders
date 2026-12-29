// The CPU-driven pipeline's draws as graph passes. Each draw site's epoch ends with a late pass recorded at execution, after the commit
// opened the site's run. Its revision is constant, since what it draws comes from its run.

#include "RenderGraph/BufferRefs.h"
#include "SceneRenderer/Extensions/DeferredRanges.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Render/Direct/SiteFrame.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/DrawFamilies/FamilySlots.h"
#include "SceneRenderer/Render/Epochs/BuildState.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Epochs/ViewEpoch.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Passes/DrawHelpers.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"
#include "SceneRenderer/Render/Shadow/ShadowFrame.h"
#include "SceneRenderer/Render/Snapshot/ViewBatches.h"

#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace SceneRenderer::Direct
{
	namespace
	{
		struct SiteBindings
		{
			Site site = Site::Depth;
			detail::SitePart part = detail::SitePart::Whole;
			RenderGraph::DeclaredRefs sequences;  // the recorder pushes refs into these
			// The recording resolves these to the images this frame's graph binds.
			std::vector<org::DeclaredResourceUse> colours, depths;
		};

		struct PreparedSite
		{
			std::uint32_t noTarget = 0;  // a bit per declared colour that the depth site's family does not draw into (Draws::HasIdTarget)
		};

		/** @brief Records the executing run's draws. */
		class SitePass final : public org::TypedRenderGraphPass<SitePass, PreparedSite, SiteBindings>
		{
		public:
			using Textures = std::vector<FrameAnchors::Texture>;

			// Record only reads the run its commit stored (TakeSiteRun) and the cull workers' batches of it.
			static constexpr bool kRecordOnWorker = true;

			using Reads = std::function<void(org::PassBuilder&)>;
			SitePass(Site a_site, Textures a_colours, Textures a_depths, Reads a_reads, detail::SitePart a_part) :
				site(a_site), part(a_part), colours(std::move(a_colours)), depths(std::move(a_depths)), reads(std::move(a_reads)) {}

			SiteBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				SiteBindings bindings{ site, part };
				for (const auto& colour : colours)
					bindings.colours.push_back(a_builder.RenderTarget(colour));
				for (const auto& depth : depths)
					bindings.depths.push_back(a_builder.DepthReadWrite(depth));
				if (reads)
					reads(a_builder);
				// The draws read t117 and t121-t123 through the frame record.
				FrameValues::Get().DeclareReads(a_builder);
				// And the batch set's sequences, through the ref every draw's push words carry.
				Draws::DeclareViewBatchReads(a_builder, bindings.sequences);
				// The sequences' rows are offsets from the payload's row parts.
				Draws::DeclarePayloadReads(a_builder);
				return bindings;
			}

			PreparedSite Prepare(const SiteBindings& a_bindings, const org::PassPrepareContext& a_preparation) const
			{
				// The draws use the ref latched when the frame took the set.
				RenderGraph::CheckDeclaredRefs(a_bindings.sequences, a_preparation, "a CPU draw site");
				PreparedSite prepared{};
				if (a_bindings.site == Site::Depth)
					for (std::size_t i = 0; i < a_bindings.colours.size(); ++i)
						if (!Draws::HasIdTarget(a_preparation, a_bindings.colours[i].View()))
							prepared.noTarget |= 1u << i;
				return prepared;
			}

			void Revision(std::vector<std::uint64_t>& a_out) const
			{
				a_out.push_back(static_cast<std::uint64_t>(site));
				a_out.push_back(static_cast<std::uint64_t>(part));
			}

			// Once the run's culls and sorts are in, so a worker never waits on the pool work that makes them.
			static void WhenRecordable(const SiteBindings& a_bindings, const PreparedSite&, const org::PassRecordContext& a_recording,
				std::function<void()> a_ready)
			{
				detail::WhenSiteRecordable(a_bindings.site, a_recording.Run(), std::move(a_ready));
			}

			static void Record(const SiteBindings& a_bindings, const PreparedSite& a_prepared, org::PassRecordContext& a_recording)
			{
				detail::SiteImages images;
				const auto resolve = [&](const std::vector<org::DeclaredResourceUse>& a_uses, std::vector<detail::SiteImages::Image>& a_out) {
					a_out.reserve(a_uses.size());
					for (const auto& use : a_uses)
						a_out.push_back({ a_recording.View(use.View()), a_recording.Resolve(use.Resource()).GetHandle() });
				};
				resolve(a_bindings.colours, images.colours);
				resolve(a_bindings.depths, images.depths);
				for (std::size_t i = 0; i < images.colours.size(); ++i)
					if ((a_prepared.noTarget >> i) & 1u)
						images.colours[i] = {};
				detail::RecordExecutingSite(a_bindings.site, a_recording.Commands(), a_recording.Run(), images, a_bindings.part);
			}

		private:
			Site site;
			detail::SitePart part;
			Textures colours, depths;
			Reads reads;
		};

		/** @brief Null when the site would declare no target, since a pass that writes nothing would be culled. */
		std::shared_ptr<org::RenderPass> MakeSitePass(Site a_site, SitePass::Textures a_colours, SitePass::Textures a_depths, SitePass::Reads a_reads = nullptr,
			detail::SitePart a_part = detail::SitePart::Whole)
		{
			std::erase(a_colours, nullptr);
			std::erase(a_depths, nullptr);
			if (a_colours.empty() && a_depths.empty())
				return nullptr;
			return std::make_shared<SitePass>(a_site, std::move(a_colours), std::move(a_depths), std::move(a_reads), a_part);
		}

		/** @brief The forward family's reads in a GPU-driven graph. */
		void DeclareMainReads(org::PassBuilder& a_builder, const Draws::Resources& a_main)
		{
			const std::span<const org::SrvView> noViews{};
			(void)a_builder.IndexBuffer(*a_main.pool->indices);
			if (a_main.scene->vertexStream)
				a_builder.ShaderResource(*a_main.scene->vertexStream, noViews);
			Draws::DeclareFrameBuffers(a_builder, a_main);
			a_builder.ShaderResource(a_main.frameConstants, noViews);
		}

		/** @brief What a main site's draws read by buffer view ref. The recording starts with a full barrier, so this is only for ordering. */
		void DeclareFrameReads(org::PassBuilder& a_builder, const Draws::Resources& a_main)
		{
			a_builder.ShaderResource(a_main.frameConstants, std::span<const org::SrvView>{});
		}

		/**
		 * @brief What a CPU-driven colour site's draws read through the colour commit's frame record. Declaring the frame textures' ids is what
		 * lets the commit read published resources without an importable export, such as Light Limit Fix's shadow data at t102.
		 */
		void DeclareColourRecordReads(org::PassBuilder& a_builder, const Draws::Resources& a_main)
		{
			Draws::DeclareFrameBuffers(a_builder, a_main);
			DeclareFrameReads(a_builder, a_main);
		}

		SitePass::Textures MainColours(const Draws::Resources& a_resources)
		{
			return { a_resources.native.begin(), a_resources.native.begin() + a_resources.targetCount };
		}

		/** @brief In the order the recording takes them: Draws::kForwardTargets colours, then the refraction normals. */
		SitePass::Textures ForwardColours(const Draws::Resources& a_resources)
		{
			return { a_resources.native[0], a_resources.taaMask, a_resources.refractionNormals };
		}

		// main.depth: main depth, the families' depth and the hosted views.
		std::shared_ptr<org::RenderPass> DepthSite(const Api::PassContext& a_context)
		{
			const auto& main = *a_context.Main();
			std::vector<std::shared_ptr<Draws::ViewResources>> hosted(a_context.hosted.begin(), a_context.hosted.end());
			// The reflection's faces draw into its target here. Take the build state's, since the render thread imports the live one.
			struct Cube
			{
				FrameAnchors::Texture target;
				std::uint32_t faces = 0;
			};
			std::vector<Cube> cubes;
			for (const auto& view : hosted)
				if (const auto* built = a_context.Build().ViewOf(view.get()); built && built->target && view->traits && DrawsOwnTarget(Direct::ViewTypeOfSet(view->traits->kind)))
					cubes.push_back({ built->target, view->traits->faces });
			// An interior's graph has none of the ID families' passes.
			SitePass::Textures ids;
			for (const auto& family : Extensions::DrawFamilies())
				if (family.taken && family.contribution.main.target && !a_context.Interior())
					if (auto target = family.contribution.main.target(*main.scene); target.Key())
						ids.push_back(std::move(target));
			return MakeSitePass(Site::Depth, std::move(ids), { main.nativeDepth },
				[resources = a_context.Main(), hosted = std::move(hosted), cubes = std::move(cubes)](org::PassBuilder& a_builder) {
					DeclareFrameReads(a_builder, *resources);
					for (const auto& cube : cubes)
						for (std::uint32_t f = 0; f < cube.faces; ++f)
							(void)a_builder.RenderTarget(cube.target, org::RtvView{ UINT32_MAX, 0, f });
					// The hosted views read their blocks through their push words.
					const std::span<const org::SrvView> noViews{};
					for (const auto& view : hosted) {
						if (view->frameConstants)
							a_builder.ShaderResource(view->frameConstants, noViews);
						if (view->blocks)
							a_builder.ShaderResource(view->blocks, noViews);
					}
				});
		}

		// main.depth, GPU-driven graph only. The CPU-driven graph's depth site records the marks itself.
		std::shared_ptr<org::RenderPass> FocusMarksSite(const Api::PassContext& a_context)
		{
			const auto& main = *a_context.Main();
			if (a_context.Conditions().cpuPipeline || !main.pool)
				return nullptr;
			return MakeSitePass(Site::Depth, {}, { main.nativeDepth }, [resources = a_context.Main()](org::PassBuilder& a_builder) { DeclareMainReads(a_builder, *resources); });
		}

		// main.colour: main colour, the decals, the families' colour and the second pass.
		std::shared_ptr<org::RenderPass> ColourSite(const Api::PassContext& a_context)
		{
			const auto& main = *a_context.Main();
			return MakeSitePass(Site::Colour, MainColours(main), { main.nativeDepth },
				[resources = a_context.Main()](org::PassBuilder& a_builder) { DeclareColourRecordReads(a_builder, *resources); });
		}

		// forward: the forward range and refraction normals, in the GPU-driven graph too.
		std::shared_ptr<org::RenderPass> ForwardSite(const Api::PassContext& a_context)
		{
			const auto& conditions = a_context.Conditions();
			const auto& main = *a_context.Main();
			if (!conditions.cpuPipeline && !main.pool)
				return nullptr;
			SitePass::Reads reads;
			if (!conditions.cpuPipeline)
				reads = [resources = a_context.Main()](org::PassBuilder& a_builder) { DeclareMainReads(a_builder, *resources); };
			else
				reads = [resources = a_context.Main()](org::PassBuilder& a_builder) { DeclareColourRecordReads(a_builder, *resources); };
			return MakeSitePass(Site::Forward, ForwardColours(main), { main.nativeDepth }, std::move(reads));
		}

		/** @brief The shadow site's reads, which order it after the passes that write them. */
		void DeclareShadowReads(org::PassBuilder& a_builder, const Draws::ShadowResources& a_shadow)
		{
			const std::span<const org::SrvView> noViews{};
			if (a_shadow.constants)
				a_builder.ShaderResource(a_shadow.constants, noViews);
			if (a_shadow.viewBlocks.buffer)
				a_builder.ShaderResource(*a_shadow.viewBlocks.buffer, noViews);
			if (a_shadow.pool && a_shadow.pool->indices)
				(void)a_builder.IndexBuffer(*a_shadow.pool->indices);
			(void)Extensions::DeclareGraphTextures(a_builder, Extensions::SunCasterClipIds());
		}

		// shadow: every shadow view and occlusion map.
		std::shared_ptr<org::RenderPass> ShadowSite(const Api::PassContext& a_context)
		{
			// The render thread imports the live maps, so take the build state's.
			const auto& depth = a_context.Build().shadowSlots->depth;
			return MakeSitePass(Site::Shadow, {}, { depth.begin(), depth.end() },
				[resources = a_context.Shadow()](org::PassBuilder& a_builder) { DeclareShadowReads(a_builder, *resources); });
		}

		/** @brief A part of first person's colour, against kPOST_ZPREPASS_COPY. */
		std::shared_ptr<org::RenderPass> FirstPersonSite(const Api::PassContext& a_context, detail::SitePart a_part)
		{
			const auto& conditions = a_context.Conditions();
			// The render thread imports the live target and main resources, so take the build state's.
			const auto* view = a_context.Build().ViewOf(a_context.View().get());
			if (!view || !view->main || (!conditions.cpuPipeline && !view->main->pool))
				return nullptr;
			SitePass::Reads reads;
			if (!conditions.cpuPipeline)
				reads = [resources = a_context.View(), main = view->main](org::PassBuilder& a_builder) {
					a_builder.ShaderResource(resources->blocks, std::span<const org::SrvView>{});
					DeclareMainReads(a_builder, *main);
				};
			else
				reads = [main = view->main](org::PassBuilder& a_builder) { DeclareColourRecordReads(a_builder, *main); };
			auto colours = a_part == detail::SitePart::Colour ? MainColours(*view->main) : ForwardColours(*view->main);
			if (a_part == detail::SitePart::Colour)
				colours.resize(std::min<std::size_t>(colours.size(), 2));
			return MakeSitePass(Site::FirstPerson, std::move(colours), { view->target }, std::move(reads), a_part);
		}

		// fp.colour, CPU-driven graph only: first person's buckets.
		std::shared_ptr<org::RenderPass> FirstPersonColourSite(const Api::PassContext& a_context) { return FirstPersonSite(a_context, detail::SitePart::Colour); }

		// fp.colour: first person's forward part, after the membranes.
		std::shared_ptr<org::RenderPass> FirstPersonForwardSite(const Api::PassContext& a_context) { return FirstPersonSite(a_context, detail::SitePart::Forward); }

		constexpr Api::PassDef kSitePasses[] = {
			{ .key = "core.z.direct", .passName = "cs.dclf.z.direct", .kind = Api::PassKind::Render, .make = &DepthSite, .cpuPipeline = true, .recordAtExecution = true },
			{ .key = "core.z.focus-marks", .passName = "cs.dclf.z.focus-marks", .kind = Api::PassKind::Render, .make = &FocusMarksSite, .cpuPipeline = true, .recordAtExecution = true, .gpuLate = true },
			{ .key = "core.direct", .passName = "cs.dclf.direct", .kind = Api::PassKind::Render, .make = &ColourSite, .cpuPipeline = true, .recordAtExecution = true },
			{ .key = "core.forward-direct", .passName = "cs.dclf.forward.direct", .kind = Api::PassKind::Render, .make = &ForwardSite, .cpuPipeline = true, .recordAtExecution = true, .gpuLate = true },
			{ .key = "core.shadow-direct", .passName = "cs.dclf.shadow.direct", .kind = Api::PassKind::Render, .make = &ShadowSite, .cpuPipeline = true, .recordAtExecution = true },
			{ .key = "view.direct-colour", .passName = "{view}.direct-colour", .kind = Api::PassKind::Render, .make = &FirstPersonColourSite, .cpuPipeline = true, .recordAtExecution = true },
			{ .key = "view.direct", .passName = "{view}.direct", .kind = Api::PassKind::Render, .make = &FirstPersonForwardSite, .cpuPipeline = true, .recordAtExecution = true, .gpuLate = true },
		};
	}

	std::span<const Api::PassDef> SitePassDefs()
	{
		return kSitePasses;
	}
}
