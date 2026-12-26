// Light Limit Fix: the classify input, the room index, the light buffers at t35-t37, the local shadow cache at t102 and t103,
// StrictLightData at PS b3 as a per-draw buffer, and the particle lights' sprites (ParticleLightSprites.h). Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LightLimitFix.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LocalShadowViews.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/ParticleLightSprites.h"
#include "SceneRenderer/Extensions/AncestorValues.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/LightCulling.h"
#include "Features/LightLimitFix/LocalShadowsPasses.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace SceneRenderer
{
	// SceneRenderer/Render/Shadow/ShadowPoints.cpp.
	bool DrawsShadowViews();
}

namespace DCLF::Integrations::LightLimitFix
{
	namespace
	{
		// PS b3: StrictLightData, a per-draw buffer.
		constexpr std::uint32_t kStrictLightDataRegister = 3;

		// Any thread. Whether Light Limit Fix is loaded.
		bool Loaded()
		{
			return globals::features::lightLimitFix.loaded;
		}

		// LLF's GetParentRoomNode: the nearest BSMultiBoundRoom or BSPortalSharedNode up the chain, by RTTI.
		const void* RoomRtti()
		{
			return REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiBoundRoom }.get();
		}

		const void* PortalRtti()
		{
			return REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSPortalSharedNode }.get();
		}

		std::uint64_t RoomMapGeneration()
		{
			return globals::features::lightLimitFix.GetRoomMapGeneration();
		}

		// LLF swaps its map on the render thread at its own point, so only a copy is posted.
		void RoomMap(Api::AncestorMapSink& a_map)
		{
			const auto& lightFix = globals::features::lightLimitFix;
			a_map.Reserve(lightFix.roomNodes.size());
			for (const auto& [node, index] : lightFix.roomNodes)
				a_map.Put(node, index);
		}

		// Its lights, light index list and light grid, while its ORG culling is active.
		bool GraphBufferIndices(std::span<std::uint32_t> a_out)
		{
			// Each reader declares the same ids, so the graph orders its reads after the culling.
			static constexpr std::array<std::string_view, 3> kIds{ LightCulling::kLightsId, LightCulling::kLightIndexListId, LightCulling::kLightGridId };
			return LightCulling::Get().IsActive() && Extensions::PublishedIndices(kIds, a_out);
		}

		template <const std::string_view& Id>
		std::string_view LocalShadowsId()
		{
			const auto& lightFix = globals::features::lightLimitFix;
			return lightFix.loaded && lightFix.LocalShadowsOnGraph() ? Id : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			// While loaded, its clusters light the effects and its rooms key the room index.
			const auto loaded = a_context.RegisterClassifyInput({ .name = "light limit fix", .sample = &Loaded });
			// The room's index in its map, looked up at a join while the map's generation is behind.
			a_context.RegisterAncestorValue({ .name = "Light Limit Fix's room index", .recordWord = kRoomRecordWord, .none = kNoRoom, .ancestorRtti = { &RoomRtti, &PortalRtti }, .whileOn = loaded, .generation = &RoomMapGeneration, .fill = &RoomMap });
			// t35-t37, which the colour passes declare.
			a_context.RegisterFrameGraphBuffers({ .name = "light limit fix", .firstRegister = kLightsRegister, .resources = { LightCulling::kLightsId, LightCulling::kLightIndexListId, LightCulling::kLightGridId }, .indices = &GraphBufferIndices });
			// The local shadow cache. EarlyPrepass updates it after the reflection's faces, which read null.
			a_context.RegisterFrameTexture({ .name = "light limit fix local shadow data", .textureRegister = kLocalShadowDataRegister, .graphResources = { LocalShadowsPasses::kDataId }, .graphId = &LocalShadowsId<LocalShadowsPasses::kDataId> });
			a_context.RegisterFrameTexture({ .name = "light limit fix local shadow maps", .textureRegister = kLocalShadowMapsRegister, .graphResources = { LocalShadowsPasses::kCacheId }, .graphId = &LocalShadowsId<LocalShadowsPasses::kCacheId> });
			// The effect sprites that give lights.
			ParticleSprites::Install(a_context);
			// StrictLightData, bound per draw, so frame blocks leave PS b3 out.
			a_context.DeclarePerDrawBuffer({ .name = "StrictLightData", .stage = Api::ShaderStage::Pixel, .constantRegister = kStrictLightDataRegister });
		}
	}

	void DrawnLocalShadowViews(std::vector<LocalShadowView>& a_out, std::vector<const RE::BSShadowLight*>& a_dropped)
	{
		a_out.clear();
		a_dropped.clear();
		const auto& views = ShadowViews::Get();
		if (!DrawsShadowViews() || !views.Valid())
			return;
		for (const auto& view : views.All()) {
			const bool local = view.kind == ShadowViews::Kind::Frustum || view.kind == ShadowViews::Kind::Parabolic;
			if (!local || view.focus || view.descriptor != 0 || !view.light)
				continue;
			if (view.dropped)
				a_dropped.push_back(view.light);
			if (!view.drawn)
				continue;
			// A light's views repeat per slot it takes, but it draws once.
			if (std::ranges::any_of(a_out, [&](const LocalShadowView& a_seen) { return a_seen.light == view.light; }))
				continue;
			a_out.push_back({ view.light, view.drawTarget, view.drawSlice });
		}
	}

	bool PickRotatedShadowLights(std::span<const RE::BSShadowLight* const> a_candidates, std::span<const RE::BSShadowLight* const> a_required,
		std::span<const RE::BSShadowLight* const> a_refused, std::uint32_t a_room, std::vector<const RE::BSShadowLight*>& a_out)
	{
		a_out.clear();
		auto& lightFix = globals::features::lightLimitFix;
		return lightFix.loaded && lightFix.PickDCLFLocalShadowLights(a_candidates, a_required, a_refused, a_room, a_out);
	}

	std::shared_ptr<const std::vector<const RE::BSShadowLight*>> ShadowLightRotation()
	{
		const auto& lightFix = globals::features::lightLimitFix;
		return lightFix.loaded ? lightFix.LocalShadowRotation() : nullptr;
	}

	bool LitFromCache(const RE::BSShadowLight* a_light)
	{
		auto& lightFix = globals::features::lightLimitFix;
		return lightFix.loaded && lightFix.LitFromLocalShadowCache(a_light);
	}

	Api::Feature Integration()
	{
		return { .name = "light limit fix", .install = &Install, .status = [] { return FeatureStatus(globals::features::lightLimitFix); } };
	}
}
