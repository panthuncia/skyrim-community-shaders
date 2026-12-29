#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/StepSource.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "EnginePorts/UiTargets.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "State.h"
#include "Utils/Logging.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace
	{
		/** @brief In the order of MenuBuild's parts. */
		constexpr std::array<PostPart, 5> kMenuParts{ PostPart::Menu, PostPart::Frozen, PostPart::FaceTint, PostPart::BookPages, PostPart::LocalMap };

		/** @brief Parts of one entry each. */
		constexpr std::uint8_t kFrozenPart = 1;
		constexpr std::uint8_t kTintPart = 2;

		/** @brief One entry per kBOOK_TEXT target. */
		constexpr std::uint8_t kBookPart = 3;

		constexpr std::uint8_t kLocalMapPart = 4;

		/** @brief None while the engine is not ready. */
		template <class Values>
		std::optional<MenuKey> MenuKeyOf(const Values& a_values)
		{
			const auto shape = ReadyShape(a_values);
			if (!shape || !IS().on)
				return std::nullopt;
			return MenuKey{ a_values.Get(Frame::Vars::DisplaySize()), shape->luminanceLevels, shape->effects, shape->states,
				Engine::UiTargets::With(a_values.Get(Frame::Vars::HdrEnabled())).hdr };
		}

		/** @brief First in the UI stage. */
		constexpr StepKey FrozenKey()
		{
			return { WorldScope::MenuCopy, Effects::ISCopy, Variant::InOut(RE::RENDER_TARGET::kMENUBG, RE::RENDER_TARGET::kFRAMEBUFFER) };
		}

		/** @brief A step of both the pre-depth stage and the UI stage. */
		constexpr StepKey TintKey()
		{
			return { WorldScope::MenuCopy, Effects::ISAlphaBlend, 0 };
		}

		/** @brief BookMenu::PreDisplay (AE 51052) draws up to four pages, into kBOOK_TEXT_0 + page. */
		constexpr std::uint32_t kBookPages = 4;

		constexpr StepKey BookKey(std::uint32_t a_page)
		{
			return { WorldScope::MenuCopy, Effects::ISCopy, Variant::InOut(kLoadedSource, RE::RENDER_TARGET::kBOOK_TEXT_0 + static_cast<std::int32_t>(a_page)) };
		}

		struct MenuStep
		{
			StepKey key;
			StepDesc desc;
		};

		/** @brief In the engine's order. Empty before the engine made kMAIN. a_hdr as MenuKey::hdr. */
		std::vector<MenuStep> MenuStepList(std::uint32_t a_levels, bool a_hdr)
		{
			std::vector<MenuStep> steps;
			const auto& targets = globals::game::renderer->GetRuntimeData().renderTargets;
			if (!targets[RE::RENDER_TARGET::kMAIN].texture)
				return steps;
			using E = Effects;
			using T = RE::RENDER_TARGET;
			const auto engine = [](std::int32_t a_target) { return StepTexture::Engine(a_target); };
			constexpr StepSampler kLinear{ 0, 1 };
			// The engine call's source and destination, which only key the steps: they read the display pair and write the interface's target.
			constexpr std::int32_t kSource = T::kMAIN, kFinal = T::kFRAMEBUFFER;
			const auto interfaceTarget = engine(a_hdr ? kHdrUiOutput : kFinal);
			const std::uint32_t permutation = a_hdr ? kHdrUiPermutation : 0u;
			const auto display = StepTexture::Engine(kDisplayMain);
			const auto add = [&](WorldScope a_scope, E::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, StepDesc a_desc) {
				a_desc.effect = a_effect;
				steps.push_back({ { a_scope, a_effect, a_variant }, std::move(a_desc) });
			};
			// A menu scene's HDR effect.
			const auto levels = a_levels;
			if (HdrLevelsFit(levels)) {
				const HdrPlace kPlace{ .menu = true, .source = kSource, .final = kFinal };
				{
					StepDesc d{ .name = "hdr.downsample", .output = engine(T::kHDR_DOWNSAMPLE0) };
					d.inputs[0] = display;
					d.samplers[0] = kLinear;
					const auto step = *HdrStepOf(kPlace, E::ISHDRDownSample4, 0);
					add(step.key.scope, step.key.effect, step.key.variant, std::move(d));
				}
				AddHdrSteps(kPlace, levels,
					{ .adapted = { engine(HdrLastTarget(levels, 0)), engine(HdrLastTarget(levels, 1)) }, .bloomSwap = engine(T::kHDR_BLURSWAP), .bloom = engine(T::kHDR_BLOOM) },
					[&](const HdrStep& a_step, StepDesc a_desc) { add(a_step.key.scope, a_step.key.effect, a_step.key.variant, std::move(a_desc)); });
				for (const bool fade : { false, true })
					for (std::uint16_t p = 0; p < 2; ++p) {
						StepDesc d{ .name = fmt::format("tonemap{}.p{}", fade ? ".fade" : "", p), .output = interfaceTarget, .permutation = permutation };
						d.inputs[0] = engine(T::kHDR_BLOOM);
						d.inputs[1] = display;
						d.inputs[2] = engine(HdrLastTarget(levels, p));
						d.samplers[0] = kLinear;
						d.samplers[2] = kLinear;
						const auto step = *HdrStepOf(kPlace, fade ? E::ISHDRTonemapBlendCinematicFade : E::ISHDRTonemapBlendCinematic, p);
						add(step.key.scope, step.key.effect, step.key.variant, std::move(d));
					}
			}
			// kMENUBG has alpha write mode 1 (SE 100412).
			{
				// The copy hides the whole scene. kMAIN's alpha does not say that: a loading screen's model is drawn over a clear to alpha 0.
				StepDesc d{ .name = "copy.main", .output = interfaceTarget, .permutation = permutation };
				d.inputs[0] = display;
				add(WorldScope::MenuCopy, E::ISCopy, Variant::InOut(T::kMAIN, kFinal), std::move(d));
				if (!a_hdr) {
					StepDesc f{ .name = "copy.frozen", .output = interfaceTarget, .blend = PackBlend(0, 0, 1, 0) };
					f.inputs[0] = engine(T::kMENUBG);
					add(WorldScope::MenuCopy, E::ISCopy, Variant::InOut(T::kMENUBG, kFinal), std::move(f));
				}
			}

			// LocalMapRenderer::Render (AE 16335), after the local map's batches in the UI stage and before the displays that read it.
			if (targets[T::kLOCAL_MAP].texture && targets[T::kLOCAL_MAP_SWAP].texture) {
				StepDesc d{ .name = "localmap", .output = engine(T::kLOCAL_MAP) };
				d.inputs[0] = engine(T::kLOCAL_MAP_SWAP);
				add(WorldScope::MenuCopy, E::ISLocalMap, Variant::InOut(T::kLOCAL_MAP_SWAP, T::kLOCAL_MAP), std::move(d));
			}

			// BookMenu::PreDisplay's RenderEffect texture form (effect 0x22). Point sampling and clamp are the call's ImageSpaceTexture defaults.
			for (std::uint32_t page = 0; page < kBookPages; ++page) {
				const auto target = T::kBOOK_TEXT_0 + static_cast<std::int32_t>(page);
				if (!targets[target].texture)
					continue;
				StepDesc d{ .name = fmt::format("book.page{}", page), .output = engine(target), .latched = 1, .permutation = kLoadedSourcePermutation };
				const auto key = BookKey(page);
				add(key.scope, key.effect, key.variant, std::move(d));
			}

			// Sixteen loaded tint masks blended over grey.
			if (targets[T::kPLAYER_FACEGEN_TINT].texture) {
				StepDesc d{ .name = "facetint", .output = engine(T::kPLAYER_FACEGEN_TINT), .latched = 0xFFFF };
				add(WorldScope::MenuCopy, E::ISAlphaBlend, 0, std::move(d));
			}
			return steps;
		}

		void BuildMenuSteps(MenuBuild& a_build)
		{
			auto& state = IS();
			const auto& table = a_build.table;
			const auto& targets = globals::game::renderer->GetRuntimeData().renderTargets;
			if (!targets[RE::RENDER_TARGET::kMAIN].texture)
				return;
			a_build.levels = a_build.key.levels;
			auto steps = MenuStepList(a_build.levels, a_build.key.hdr);

			for (const auto part : kMenuParts)
				state.post[static_cast<std::size_t>(part)].batch.clear();
			std::array<std::vector<FrameAnchors::PassDesc>, kMenuParts.size()> partPasses;
			for (auto& step : steps) {
				// The menu client's steps take its next entry. The others have the entry their part says.
				const bool book = step.key.scope == WorldScope::MenuCopy && step.key.effect == Effects::ISCopy && Variant::InOf(step.key.variant) == kLoadedSource;
				const auto p = static_cast<std::uint8_t>(step.key == FrozenKey() ? kFrozenPart : step.key == TintKey()              ? kTintPart :
																							 book                                   ? kBookPart :
																							 step.key.effect == Effects::ISLocalMap ? kLocalMapPart :
																																	  0);
				auto& owner = state.post[static_cast<std::size_t>(kMenuParts[p])];
				const auto entry = table->parts[p].count;
				if (p != 0 && p != kBookPart && entry != 0)
					continue;
				std::string error;
				auto spec = MakeStepSpec(step.desc, entry, error);
				if (!spec) {
					logger::info("[ORG] ImageSpace: menu step {} has no pass in this setup ({})", step.desc.name, error);
					continue;
				}
				AddStep(*table, p, step.key, spec);
				// Every UI stage hook runs before its commit, so an unused step skips and folds its barriers.
				auto pass = StepPassDesc(table, p, entry, owner, spec);
				// No rows: the engine opens the passes it draws.
				pass.row = -1;
				partPasses[p].push_back(std::move(pass));
			}
			const auto makeDesc = [](PostPart a_part, std::vector<FrameAnchors::PassDesc> a_passes) {
				auto desc = PartClientDesc(static_cast<std::size_t>(a_part), std::move(a_passes));
				// Each engine call of a frame is its own tap.
				desc.repeats = true;
				desc.segmentOnly = true;
				return desc;
			};
			for (std::size_t part = 0; part < kMenuParts.size(); ++part)
				if (!partPasses[part].empty())
					a_build.descs[part] = makeDesc(kMenuParts[part], std::move(partPasses[part]));
			if (!a_build.descs[kFrozenPart] && !a_build.key.hdr)
				logger::info("[ORG] ImageSpace: the frozen composite has no pass; a menu over a frozen world draws no frozen frame");
			logger::info(
				"[ORG] ImageSpace: the menus' and the loading screen's composites are CS passes: {} passes ({} luminance levels), built "
				"for the revision starting now",
				table->parts[0].count, a_build.levels);
		}

		struct LoadedSources
		{
			SourcesAt sources{};
			std::shared_ptr<const void> owners;
		};

		/**
		* @brief The loaded textures of a_slots, held with the run. An unset slot, one with an engine target (logged once, since the graph has no
		* declared read of it) and one that can never be read get the null texture.
		* @return False while a texture is still loading. These steps' results are kept (a baked face, a page of a book), so the caller asks again.
		*/
		bool ResolveLoadedSources(std::uint32_t a_slots, LoadedSources& a_out)
		{
			auto owners = std::make_shared<std::vector<std::shared_ptr<const void>>>();
			SourcesAt sources{};
			std::string targets;
			for (std::uint32_t slot = 0; slot < kMaxSlots; ++slot) {
				if (!(a_slots & (1u << slot))) {
					sources[slot] = 0;
					continue;
				}
				ID3D11ShaderResourceView* view = nullptr;
				std::int32_t target = -1;
				StepSource::SlotSource(slot, target, view);
				if (target >= 0)
					targets += fmt::format("{}t{} {}", targets.empty() ? "" : ", ", slot, NameForLog(target));
				auto& textures = ::DCLF::GpuTextures::Get();
				auto resolved = textures.ResolveBinding(target < 0 ? view : nullptr, kImageSpaceTag);
				if (resolved.State().answer == Util::Answer::Never) {
					static Util::ReasonLog s_unread("[ORG] ImageSpace: a loaded-texture step reads the null texture", spdlog::level::warn);
					s_unread.Report("a texture was rejected", ::DCLF::GpuTextures::DescribeFailure(view, slot, resolved.State()));
				}
				::DCLF::GpuTextures::Binding binding;
				const auto outcome = textures.OrNull(std::move(resolved)).Take(binding);
				if (outcome.Waits())
					return false;
				if (!outcome.Ready())
					RenderGraph::Fatal("ImageSpace", "the zero Texture2D view could not be made");
				sources[slot] = binding.index;
				if (binding.owner)
					owners->push_back(std::move(binding.owner));
			}
			if (!targets.empty()) {
				static Util::ReasonLog s_targets("[ORG] ImageSpace: a loaded-texture step");
				s_targets.Report("slots that hold engine targets read the null texture", targets);
			}
			a_out.sources = sources;
			a_out.owners = std::move(owners);
			return true;
		}
	}

	MenuSteps& Menu()
	{
		static MenuSteps menu;
		return menu;
	}

	void DeclareMenuSteps()
	{
		const auto dependencies = Frame::DependsOn(Frame::Vars::DisplaySize(), Frame::Vars::EngineTargetShapes(), Frame::Vars::EngineImageSpace(), Frame::Vars::HdrEnabled());
		Menu().group.Declare(kMenuParts, dependencies, [](const Frame::Inputs& a_in) { return MenuKeyOf(a_in); }, [](MenuBuild& a_build) { BuildMenuSteps(a_build); });
	}

	void WantMenuPrograms(const Frame::Vars::ImageSpaceShape& a_shape)
	{
		if (!IS().on || a_shape.effects == 0)
			return;
		// For the HDR state the frames start with. The other state's are built before the revision that switches HDR.
		const bool hdr = Engine::UiTargets::With(Frame::Vars::Written(Frame::Vars::HdrEnabled())).hdr;
		std::size_t made = 0;
		for (const auto& step : MenuStepList(a_shape.luminanceLevels, hdr)) {
			std::string error;
			made += MakeStepSpec(step.desc, 0, error) ? 1 : 0;
		}
		logger::info("[ORG] ImageSpace: the composites' programs are wanted for {} steps ({} luminance levels), before their first revision", made,
			a_shape.luminanceLevels);
	}

	bool MenuStepNow(std::size_t a_effect)
	{
		const auto& menu = Menu();
		const auto id = kEffects[a_effect].id;
		return IS().on && (!menu.calls.empty() || id == Effects::ISAlphaBlend);
	}

	void TakeMenuStep(std::size_t a_effect)
	{
		using E = Effects;
		auto& menu = Menu();
		// A menu can draw before the first revision, such as the first loading screen.
		if (!menu.group.Registered()) {
			return;
		}
		const auto id = kEffects[a_effect].id;
		StepKey key{};
		bool known = false;
		if (id == E::ISAlphaBlend) {
			key = { WorldScope::MenuCopy, id, 0 };
			known = true;
		} else if (!menu.calls.empty() && menu.calls.back().effect == static_cast<std::uint32_t>(RE::ImageSpaceManager::GetCurrentIndex(id))) {
			const auto& call = menu.calls.back();
			key = { WorldScope::MenuCopy, id, Variant::InOut(call.source, call.destination) };
			known = call.source >= 0 && call.destination >= 0;
		}
		StageMenuKey(key, known, a_effect);
	}

	void StageMenuKey(const StepKey& a_key, bool a_known, std::size_t a_effect)
	{
		auto& state = IS();
		auto& menu = Menu();
		const auto& key = a_key;
		const bool known = a_known;
		// In a capture frame the post stage left the final image in the final target. Nothing to draw.
		if (known && key == FrozenKey() && Frame::Driver::Current().kind == Frame::Kind::FrozenWorld && Frame::Driver::Current().capture)
			return;
		// With HDR on, the scene texture still holds the frozen world, which the HDR composite reads.
		if (known && key == FrozenKey() && Engine::UiTargets::DrawsIntoHdrUi())
			return;
		const auto find = known ? menu.group.Find(key, Anchor::ImageSpace) : StepFind<MenuBuild>{ .found = menu.group.AheadOfNewest() ? StepFound::Behind : StepFound::NoPass };
		if (find.found == StepFound::Behind) {
			// New sizes whose revision is not adopted yet.
			return;
		}
		if (find.found == StepFound::NoPass) {
			const auto& call = menu.calls.empty() ? MenuSteps::EffectCall{} : menu.calls.back();
			const auto where = fmt::format(" (RenderEffect {} from rt{} into rt{})", call.effect, call.source, call.destination);
			Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, Frame::SegmentId::Count,
				fmt::format("{} (variant {:#x}){} outside the world chain has no CS pass; it draws nothing", kEffects[a_effect].effectName, key.variant, where));
			return;
		}
		const bool isTint = find.at.part == 2;
		auto& client = state.post[static_cast<std::size_t>(menu.group.PartOf(find.at.part))];
		if (!find.place.InStage()) {
			Frame::Driver::NoteTapError(Frame::Driver::TapError::NotDeclared, isTint ? Frame::SegmentId::Count : Frame::SegmentId::Ui,
				fmt::format("{} (variant {:#x}) of {} came while no open stage holds the client; it draws nothing", kEffects[a_effect].effectName, key.variant, client.id));
			return;
		}
		const auto entry = find.at.entry;
		if (find.found == StepFound::NotHeld || !find.Part().Made(entry)) {
			// Nothing is drawn until the schedule holds the build.
			if (menu.lagged++ == 0)
				logger::info("[ORG] ImageSpace: {} waits for the build with the menu composites; it draws nothing until then (counted)", kEffects[a_effect].effectName);
			return;
		}
		const auto* spec = find.Part().SpecOf(entry);
		const auto latched = spec ? LatchedSlots(spec->key.effect, spec->permutation) : 0u;
		LoadedSources loaded;
		if (latched && !ResolveLoadedSources(latched, loaded))
			return;
		StageStep(client, entry, spec, a_effect, {});
		if (latched) {
			client.batch.back().sources = loaded.sources;
			client.batch.back().source = std::move(loaded.owners);
		}
	}
}
