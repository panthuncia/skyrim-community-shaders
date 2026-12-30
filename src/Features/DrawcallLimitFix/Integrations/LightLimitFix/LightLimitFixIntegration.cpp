#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LightLimitFix.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LocalShadowViews.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/ParticleLightSprites.h"
#include "SceneRenderer/Extensions/AncestorValues.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/LightCulling.h"
#include "Features/LightLimitFix/LocalShadowsPasses.h"

#include <Render/Runtime/NullViews.h>
#include <array>
#include <cstdint>
#include <span>

namespace DCLF::Integrations::LightLimitFix
{
	namespace
	{
		bool Loaded()
		{
			return globals::features::lightLimitFix.loaded;
		}

		// As Light Limit Fix's GetParentRoomNode: the nearest BSMultiBoundRoom or BSPortalSharedNode up the chain.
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

		// A copy, since Light Limit Fix swaps its map on the render thread at its own point.
		void RoomMap(Api::AncestorMapSink& a_map)
		{
			const auto& lightFix = globals::features::lightLimitFix;
			a_map.Reserve(lightFix.roomNodes.size());
			for (const auto& [node, index] : lightFix.roomNodes)
				a_map.Put(node, index);
		}

		template <const std::string_view& Id>
		std::string_view CullingId()
		{
			return LightCulling::Get().IsActive() ? Id : std::string_view{};
		}

		template <const std::string_view& Id>
		std::string_view LocalShadowsId()
		{
			const auto& lightFix = globals::features::lightLimitFix;
			return lightFix.loaded && lightFix.LocalShadowsOnGraph() ? Id : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterClassifyInput({ .input = Api::ClassifyInput::LightLimitFix, .sample = &Loaded });
			a_context.RegisterAncestorValue({ .name = "Light Limit Fix's room index", .recordWord = kRoomRecordWord, .none = -1, .ancestorRtti = { &RoomRtti, &PortalRtti }, .whileOn = Api::ClassifyInput::LightLimitFix, .generation = &RoomMapGeneration, .fill = &RoomMap });
			// The clusters are the main camera's, so the reflection's faces read null.
			a_context.RegisterFrameTexture({ .name = "light limit fix lights", .textureRegister = 35, .graphResources = { LightCulling::kLightsId }, .graphId = &CullingId<LightCulling::kLightsId>, .declared = org::runtime::NullViewKind::StructuredBuffer });
			a_context.RegisterFrameTexture({ .name = "light limit fix light index list", .textureRegister = 36, .graphResources = { LightCulling::kLightIndexListId }, .graphId = &CullingId<LightCulling::kLightIndexListId>, .declared = org::runtime::NullViewKind::StructuredBuffer });
			a_context.RegisterFrameTexture({ .name = "light limit fix light grid", .textureRegister = 37, .graphResources = { LightCulling::kLightGridId }, .graphId = &CullingId<LightCulling::kLightGridId>, .declared = org::runtime::NullViewKind::StructuredBuffer });
			// EarlyPrepass updates the local shadow cache after the reflection's faces, which read null.
			a_context.RegisterFrameTexture({ .name = "light limit fix local shadow data", .textureRegister = 102, .graphResources = { LocalShadowsPasses::kDataId }, .graphId = &LocalShadowsId<LocalShadowsPasses::kDataId>, .declared = org::runtime::NullViewKind::StructuredBuffer });
			a_context.RegisterFrameTexture({ .name = "light limit fix local shadow maps", .textureRegister = 103, .graphResources = { LocalShadowsPasses::kCacheId }, .graphId = &LocalShadowsId<LocalShadowsPasses::kCacheId>, .declared = org::runtime::NullViewKind::Texture2DArray });
			ParticleSprites::Install(a_context);
			a_context.DeclarePerDrawBuffer({ .name = "StrictLightData", .stage = Api::ShaderStage::Pixel, .constantRegister = 3 });
		}
	}

	void DrawnLocalShadowViews(std::vector<LocalShadowView>& a_out, std::vector<const RE::BSShadowLight*>& a_dropped)
	{
		a_out.clear();
		a_dropped.clear();
		const auto& views = ShadowViews::Get();
		if (!views.DclfDraws() || !views.Valid())
			return;
		for (const auto& view : views.All()) {
			const bool local = view.kind == ShadowViews::Kind::Frustum || view.kind == ShadowViews::Kind::Parabolic;
			if (!local || view.focus || view.descriptor != 0 || !view.light)
				continue;
			if (view.dropped)
				a_dropped.push_back(view.light);
			if (!view.drawn)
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
