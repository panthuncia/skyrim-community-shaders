// The draw families' frame decisions, in the game half. Each taken family decides, the result is published as the
// frame's ownership, and the pipeline lane is asked for the slot's pipelines.

#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Internal.h"
#include "Snapshot/Publication.h"
#include "Utils/Game.h"

#include <algorithm>

namespace SceneRenderer
{
	namespace
	{
		/** @brief How far a family's pipelines are, as this frame's catalog and the last published render state show them. */
		struct FamilyBuild
		{
			FamilyPipelines pipelines;
			bool built = false;     // the catalog has them
			bool recorded = false;  // the adopted revision draws with them
			bool failed = false;    // they cannot be built
		};

		/** @brief Asks the pipeline lane for a family's pipelines. False while the engine has no shader for the family. */
		bool AskFamily(Api::DrawFamily a_family)
		{
			auto* shader = static_cast<RE::BSShader*>(const_cast<void*>(Extensions::DrawFamilyOf(a_family).contribution.frame.programSource()));
			if (!shader)
				return false;
			auto& drawPipelines = DrawPipelines::Get();
			drawPipelines.SetFamilyInputs(a_family, *shader);  // the lane only reads it
			drawPipelines.RequestFamily(a_family);
			return true;
		}

		FamilyBuild FamilyBuildOf(Api::DrawFamily a_family)
		{
			FamilyBuild build;
			const auto f = static_cast<std::size_t>(a_family);
			const auto* catalog = FrameCatalog();
			build.built = CatalogFamilyPipelines(catalog, a_family, build.pipelines);
			build.failed = catalog && catalog->families[f].failed;
			// The adopted revision is the render side's, as it last published it.
			const auto* render = IndirectDraws::Get().FamilyInputs();
			const auto adopted = render ? render->adopted[f] : nullptr;
			build.recorded = adopted && adopted->depth == build.pipelines.depth && adopted->colour == build.pipelines.colour &&
			                 adopted->colour2 == build.pipelines.colour2;
			return build;
		}
	}
}

namespace SceneRenderer::Api
{
	bool DrawFamilyFrame::Pipelines(bool a_drawable) const
	{
		// Until the frame's catalog has the family's pipelines, the family waits and nobody draws it.
		(void)AskFamily(family);
		// Until a revision made from a catalog with these pipelines is adopted, the family waits, so no frame claims it with nothing to draw it.
		const auto [pipelines, built, recorded, failed] = FamilyBuildOf(family);
		const bool owned = built && a_drawable && recorded;
		if (owned) {
			auto& published = scene->familyPipelines[static_cast<std::size_t>(family)];
			const auto current = published.Load();
			if (!current || current->depth != pipelines.depth || current->colour != pipelines.colour ||
				current->colour2 != pipelines.colour2)
				published.Publish(std::make_shared<const FamilyPipelines>(pipelines));
		}
		DrawPipelines::Get().NoteFamilyWait(family, !built && !failed);
		// Drawable but not ready, and nothing failed, so the family waits. A failed build's objects are never drawn, so waiting would not help.
		if (waits)
			*waits = a_drawable && !owned && !failed;
		return owned;
	}
}

namespace SceneRenderer
{
	void IndirectDraws::PublishFamilyRenderState()
	{
		if (!impl)
			return;
		auto state = std::make_shared<FamilyRenderState>();
		for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f)
			state->adopted[f] = AdoptedFamilyPipelines(static_cast<Api::DrawFamily>(f));
		impl->familyRenderState.Publish(std::move(state));
	}

	const FamilyRenderState* IndirectDraws::FamilyInputs() const
	{
		return impl ? impl->familyInputs.get() : nullptr;
	}

	void IndirectDraws::DecideDrawFamilies(std::uint32_t a_frame)
	{
		// One render state for the whole decision: the last the render side published.
		impl->familyInputs = impl->familyRenderState.Load();
		auto* scene = impl->scene.get();
		// The families draw an exterior's objects. The world map opened in an interior shows none of them, and the graph of an interior
		// has no passes for them.
		const auto& update = Snapshot::Building();
		const bool exterior = !Util::IsInterior() && !(update && update->engine.interior);
		for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f) {
			const auto& entry = Extensions::DrawFamilies()[f];
			if (!entry.taken)
				continue;
			const auto family = static_cast<Api::DrawFamily>(f);
			// A frame without claims draws no family, and neither is a family drawn that is off or not set up.
			bool owned = false, waits = false, empty = false, expected = false, building = false, failed = false;
			// The CPU pipeline draws a family only through its main.direct. One without it is not drawn there.
			if (scene && Draws::FamilySetUp(*scene, family) && Extensions::DrawFamilyOn(family) && !Scene::FrameView::Get().NotDrawingYet() &&
				(!Direct::CpuFrame() || entry.contribution.main.direct)) {
				owned = entry.contribution.frame.decide({ a_frame, scene, family, &waits, &empty });
				// An exterior asks for the pipelines before the family has anything to draw. The engine attaches tree LOD and grass in
				// game updates that an open loading menu stops, so under a load's hold there is nothing yet to ask for them.
				expected = exterior && AskFamily(family);
				if (expected) {
					const auto build = FamilyBuildOf(family);
					failed = build.failed;
					building = !failed && !(build.built && build.recorded);
				}
			}
			impl->familyOwned[f].store(owned, std::memory_order_release);
			impl->familyWaiting[f].store(!owned && waits, std::memory_order_release);
			impl->familyEmpty[f].store(!owned && empty, std::memory_order_release);
			impl->familyBuilding[f].store(building, std::memory_order_release);
			impl->familyFailed[f].store(failed, std::memory_order_release);
			impl->familyExpected[f].store(expected, std::memory_order_release);
			if (entry.contribution.frame.owned)
				entry.contribution.frame.owned(owned);
		}
	}

	bool IndirectDraws::DrawFamilyOwned(Api::DrawFamily a_family) const
	{
		return impl && impl->familyOwned[static_cast<std::size_t>(a_family)].load(std::memory_order_acquire);
	}

	std::uint32_t IndirectDraws::DrawFamiliesWaiting() const
	{
		if (!impl)
			return 0u;
		std::uint32_t waiting = 0;
		for (const auto& family : impl->familyWaiting)
			waiting += family.load(std::memory_order_acquire) ? 1u : 0u;
		return waiting;
	}

	std::uint32_t IndirectDraws::DrawFamiliesNotReady() const
	{
		if (!impl)
			return 0u;
		std::uint32_t count = 0;
		for (std::size_t f = 0; f < Extensions::kDrawFamilies; ++f) {
			bool notReady = impl->familyWaiting[f].load(std::memory_order_acquire) || impl->familyBuilding[f].load(std::memory_order_acquire);
			for (std::size_t v = 0; v < Extensions::Views().views.size() && !notReady; ++v)
				notReady = impl->View(Api::ViewSetAt(v)).faces[f].building.load(std::memory_order_acquire);
			count += notReady ? 1u : 0u;
		}
		return count;
	}
}
