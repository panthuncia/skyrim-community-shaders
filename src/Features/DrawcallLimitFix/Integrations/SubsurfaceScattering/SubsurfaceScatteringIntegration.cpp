// Subsurface Scattering: the "beast race" reference fact and the IsBeastRace object flag. The fact is read on the capturing thread, the flag on the join pool.
// Also the frame's skin objects, whose bounds the post-process runs over.

#include "Features/DrawcallLimitFix/Integrations/SubsurfaceScattering/SubsurfaceScattering.h"
#include "SceneRenderer/Extensions/Commits.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Shading/LightingConstants.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/SubsurfaceScattering.h"
#include "ShaderCache.h"
#include "Utils/Game.h"

#include <ankerl/unordered_dense.h>

#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace DCLF::Integrations::SubsurfaceScattering
{
	namespace
	{
		// Its bit in the node records' facts, set at install before any capture.
		Api::ReferenceFactId beastFact;

		// The node's actor's race keyword. True without an actor or race, or while the feature or keyword is missing. Runs in a copy group member.
		bool BeastOf(const RE::TESObjectREFR& a_reference)
		{
			const auto& sss = globals::features::subsurfaceScattering;
			if (!sss.loaded || !sss.isBeastRaceKeyword)
				return true;
			if (auto* actor = const_cast<RE::TESObjectREFR&>(a_reference).As<RE::Actor>())
				if (auto* race = actor->GetRace())
					return race->HasKeyword(sss.isBeastRaceKeyword);
			return true;
		}

		/** @brief IsBeastRace for a kFace or kFaceGenRGBTint face property, from the node record. */
		bool BeastRaceFace(const Api::LightingJoinView& a_view)
		{
			using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
			const auto& sss = globals::features::subsurfaceScattering;
			if (!sss.loaded || !sss.isBeastRaceKeyword || !(a_view.property.flags & (static_cast<std::uint64_t>(Flag::kFace) | static_cast<std::uint64_t>(Flag::kFaceGenRGBTint))))
				return false;
			return a_view.Fact(beastFact);
		}

		bool FixedBound(const Api::LightingJoinView& a_view)
		{
			return a_view.leaf.node && (a_view.leaf.node->flags & static_cast<std::uint32_t>(RE::NiAVObject::Flag::kFixedBound));
		}

		/** @brief The object slots bound to a pipeline that writes the subsurface mask, kept from the change log. Render thread. */
		struct SkinSlots
		{
			LogCursor changes;
			ankerl::unordered_dense::set<std::uint32_t> slots;

			// Lighting.hlsl writes the mask under SKIN, which these techniques define for heads, hands, bodies and their overlays.
			// Forward objects draw after the scattering.
			static bool WritesMask(const SceneTables& a_tables, std::uint32_t a_slot)
			{
				using Technique = SIE::ShaderCache::LightingShaderTechniques;
				if (a_slot >= a_tables.objects.size())
					return false;
				const auto& object = a_tables.objects[a_slot];
				if ((object.flags & (kObjectFree | kObjectNoBindings | kObjectForward)) || object.pipelineIndex >= a_tables.pipelines.size())
					return false;
				const auto descriptor = a_tables.pipelines[object.pipelineIndex].pixelDescriptor;
				const auto technique = static_cast<Technique>((descriptor >> 24) & 0x3fu);
				return (descriptor & static_cast<std::uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred)) &&
				       (technique == Technique::Facegen || technique == Technique::FacegenRGBTint);
			}

			void Evaluate(const SceneTables& a_tables, std::uint32_t a_slot)
			{
				if (WritesMask(a_tables, a_slot))
					slots.insert(a_slot);
				else
					slots.erase(a_slot);
			}

			void Follow(const SceneTables& a_tables, std::uint32_t a_generation)
			{
				if (!changes.Continues(a_tables.changeLog, a_generation)) {
					slots.clear();
					for (std::uint32_t slot = 0; slot < a_tables.objects.size(); ++slot)
						Evaluate(a_tables, slot);
					changes.Restart(a_generation);
				} else {
					for (const auto& change : changes.Unread(a_tables.changeLog))
						if (change.causes & kChangeBindings)
							Evaluate(a_tables, change.slot);
				}
				changes.Advance(a_tables.changeLog);
			}
		} skinSlots;

		struct SkinObject
		{
			std::uint32_t slot = 0;  // its placement row
			bool fixedBound = false;
		};
		// The frame's, from its colour commit. Render thread.
		std::vector<SkinObject> frameSkin;

		/** @brief The frame's skin, which the post-process runs over. */
		void Commit(const Api::CommitContext& a_commit)
		{
			auto& sss = globals::features::subsurfaceScattering;
			if (a_commit.kind != Api::CommitKind::Colour || !sss.loaded)
				return;
			const auto& tables = a_commit.tables;
			skinSlots.Follow(tables, SceneRenderer::Scene::FrameView::Get().GetTablesGeneration());
			frameSkin.clear();
			// Skin the world map hides is in no view.
			const std::uint32_t hidden = SceneRenderer::Scene::FrameView::Get().MapHidesWorld() ? kObjectMapHidden : 0u;
			for (const std::uint32_t slot : skinSlots.slots) {
				// The first person's arms lack the member flag: they draw after the scattering, with a camera of their own.
				if (slot < tables.objects.size() && (tables.objects[slot].flags & kObjectMember) && !(tables.objects[slot].flags & hidden))
					frameSkin.push_back({ slot, slot < tables.featureBits.size() && (tables.featureBits[slot] & kFeatureFixedBound) });
			}
			sss.validMaterials = !frameSkin.empty();
		}

		using SkinRects = ::SubsurfaceScattering::SkinRects;

		/** @brief SubsurfaceScattering::skinRects. */
		SkinRects FrameSkinRects(float a_reach, std::size_t a_limit)
		{
			const float2 size = Util::RenderSize();
			const Util::ScreenRect whole{ 0, 0, static_cast<uint>(std::ceil(size.x)), static_cast<uint>(std::ceil(size.y)) };
			SkinRects skinRects;
			// The rows the frame draws with: blended between the game's steps, like the camera their bounds are projected with.
			const auto* rows = FrameValues::Get().RowsIfDone();
			const char* unknown = rows ? nullptr : "the frame's placements are still being made";
			// The engine fits a bound to a pose that can be a step older than the drawn one.
			constexpr float kPoseSlack = 1.1f;
			for (std::size_t i = 0; !unknown && i < frameSkin.size(); ++i) {
				const auto& skin = frameSkin[i];
				if (skin.fixedBound || skin.slot >= rows->size()) {
					unknown = skin.fixedBound ? "an object has a fixed bound" : "an object has no placement yet";
					break;
				}
				const float* bound = (*rows)[skin.slot].bound;
				// Hidden this frame: no view draws it.
				if (bound[3] == kHiddenBoundRadius)
					continue;
				// An unbounded object's radius is FLT_MAX, that of a row not sampled yet is 0.
				if (!(bound[3] > 0.0f && bound[3] < 1e6f) || !std::isfinite(bound[0] + bound[1] + bound[2])) {
					unknown = "an object has no usable bound";
					break;
				}
				const float extent = bound[3] * kPoseSlack + a_reach;
				skinRects.Add(Util::ProjectBoxToScreenRect({ bound[0], bound[1], bound[2] }, { extent, extent, extent }, size), a_limit);
			}
			if (unknown) {
				skinRects = {};
				skinRects.Add(whole);
			}
			// Whole groups can reach past the render size, where the targets hold other frames' pixels.
			for (auto& rect : std::span(skinRects.rects).first(skinRects.count)) {
				rect.right = std::min(rect.right, whole.right);
				rect.bottom = std::min(rect.bottom, whole.bottom);
			}

			static bool wholeLogged = false, rectLogged = false;
			if (unknown && !std::exchange(wholeLogged, true))
				logger::info("[DCLF] subsurface scattering runs over the whole render size: {} ({} skin objects; logged once)", unknown, frameSkin.size());
			else if (!unknown && skinRects.count && !std::exchange(rectLogged, true))
				logger::info("[DCLF] subsurface scattering runs over {} rects of {}x{}, the first {}x{} at {},{} ({} skin objects; logged once)", skinRects.count,
					whole.right, whole.bottom, skinRects.rects[0].Width(), skinRects.rects[0].Height(), skinRects.rects[0].left, skinRects.rects[0].top, frameSkin.size());
			return skinRects;
		}

		void Install(Api::InstallContext& a_context)
		{
			globals::features::subsurfaceScattering.skinRects = &FrameSkinRects;
			// True for a node without a reference, matching the record's default.
			beastFact = a_context.RegisterReferenceFact({ .name = "beast race", .none = true, .sample = &BeastOf });
			a_context.RegisterLightingObjectFlag({ .objectFlag = kObjectBeastRace, .recordFlag = kRecordBeastRace, .applies = &BeastRaceFace });
			a_context.RegisterFeatureObjectBit({ .bit = kFeatureFixedBound, .applies = &FixedBound });
			a_context.RegisterCommitHook({ .name = "subsurface scattering skin", .commit = &Commit });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "subsurface scattering", .install = &Install, .status = [] { return FeatureStatus(globals::features::subsurfaceScattering); } };
	}
}
