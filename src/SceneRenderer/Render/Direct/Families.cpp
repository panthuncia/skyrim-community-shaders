// The CPU pipeline's draw families: tree LOD and grass. The depth run resolves each family's row and arguments once a frame, and the
// colour run draws the same ones, since colour tests EQUAL.

#include "SceneRenderer/Render/Direct/SiteFrame.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Main/Resources.h"

#include <Resources/Buffers/Buffer.h>
#include <rhi.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <vector>

namespace SceneRenderer::Direct::detail
{
	namespace
	{
		using FamilyFrame = std::vector<FamilyDraw>;

		/** @brief Render thread, depth run. What the frame draws, complete, with the families that write IDs last. */
		std::shared_ptr<FamilyFrame> ResolveFamilies(FrameSlot& a_slot, const MainCommitInputs& a_inputs)
		{
			if (!a_inputs.adopted || !a_inputs.resources || !a_inputs.resources->scene)
				return nullptr;
			const auto& scene = *a_inputs.resources->scene;
			const auto& draws = IndirectDraws::Get();
			auto frame = std::make_shared<FamilyFrame>();
			for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f) {
				const auto family = static_cast<Api::DrawFamily>(f);
				const auto resolve = Extensions::DrawFamilies()[f].contribution.main.direct;
				if (!resolve || !draws.DrawFamilyOwned(family) || !Draws::FamilySetUp(scene, family))
					continue;
				auto pipelines = Draws::FamilyPipelinesOf(scene, family);
				Api::DrawFamilyDirect direct{ scene, *a_inputs.adopted };
				if (!pipelines || !resolve(direct) || !direct.arguments)
					continue;
				const auto arguments = direct.arguments->GetAPIResource().GetHandle();
				if (!arguments.valid())
					continue;
				auto& draw = frame->emplace_back(FamilyDraw{ .family = f, .pipelines = std::move(pipelines), .row = direct.row, .arguments = arguments });
				a_slot.holds.push_back(std::move(direct.arguments));
				if (direct.indices) {
					draw.indices = direct.indices->buffer->GetAPIResource().GetHandle();
					a_slot.holds.push_back(std::move(direct.indices));
				}
			}
			(void)std::ranges::stable_partition(*frame, [](const FamilyDraw& a_draw) { return !Extensions::Resolves(a_draw.family); });
			return frame;
		}

		/** @brief Colour or depth only, all loaded. */
		struct FamilyPass
		{
			std::array<rhi::ColorAttachment, Draws::kColorTargets> colours{};
			rhi::ColorAttachment ids{};
			rhi::DepthAttachment depth{};
			rhi::PassBeginInfo begin{};

			FamilyPass(const SiteRun& a_run, bool a_colours, const char* a_name)
			{
				const auto& targets = *a_run.targets;
				const auto& shape = *a_run.shape;
				for (std::uint32_t i = 0; a_colours && i < targets.count; ++i)
					colours[i] = { .rtv = targets.colours[i], .resource = targets.colourResources[i] };
				depth = { .dsv = targets.depth, .stencilLoad = rhi::LoadOp::Load, .stencilStore = rhi::StoreOp::Store };
				begin.colors = { colours.data(), a_colours ? targets.count : 0u };
				begin.depth = &depth;
				begin.width = shape.width;
				begin.height = shape.height;
				begin.minDepth = shape.minDepth;
				begin.maxDepth = shape.maxDepth;
				begin.contents = rhi::PassContents::Inline;
				begin.debugName = a_name;
			}
			/** @brief The CPU pipeline's one depth pass starts the ID target at no ID. */
			void UseIds(const FamilyTarget& a_target)
			{
				ids.rtv = a_target.view;
				ids.resource = a_target.resource;
				ids.loadOp = rhi::LoadOp::Clear;
				ids.clear.rgba[3] = 0.0f;
				begin.colors = { &ids, 1u };
			}
			FamilyPass(const FamilyPass&) = delete;
			FamilyPass& operator=(const FamilyPass&) = delete;
		};
	}

	void PrepareFamilies(FrameSlot& a_slot, SiteRun& a_run, const MainCommitInputs& a_inputs)
	{
		// Without a depth run the families were not culled, and their colour has no depth to test against.
		if (a_run.site == Site::Depth)
			a_slot.familyState = ResolveFamilies(a_slot, a_inputs);
		if (const auto* frame = static_cast<const FamilyFrame*>(a_slot.familyState.get()))
			a_run.bindings.families = *frame;
	}

	void RecordFamilies(rhi::CommandList& a_list, SiteRun& a_run, bool a_depthPass)
	{
		const auto families = a_run.bindings.families;
		auto& slot = *a_run.slot;
		if (!slot.set || families.empty())
			return;
		const auto record = [&](const FamilyPass& a_pass, std::span<const FamilyDraw> a_draws) {
			a_list.BeginPass(a_pass.begin);
			RecordContext context{ a_list, *slot.set, ViewType::Main, 0, a_run.site, a_depthPass, a_run.bindings, &slot.counters };
			if (BeginList(context))
				RecordFamilyDraws(context, a_draws);
			a_list.EndPass();
		};
		const auto plain = families.first(static_cast<std::size_t>(std::ranges::count_if(families, [](const FamilyDraw& a_draw) { return !Extensions::Resolves(a_draw.family); })));
		if (!plain.empty()) {
			const FamilyPass pass(a_run, !a_depthPass, a_depthPass ? "DCLF direct families depth" : "DCLF direct families colour");
			record(pass, plain);
		}
		if (!a_depthPass)
			return;
		// A family that writes IDs draws in a pass of its own, and its feature's resolve pass draws its colour.
		for (const FamilyDraw& draw : families.subspan(plain.size()))
			// The target may not exist (Draws::HasIdTarget).
			if (const auto& target = a_run.familyTargets[draw.family]; target.resource.valid()) {
				FamilyPass pass(a_run, false, "DCLF direct family IDs");
				pass.UseIds(target);
				record(pass, { &draw, 1 });
			}
	}
}
