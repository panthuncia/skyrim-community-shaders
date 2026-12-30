// Advanced Skin's wetness field. Its material table is in SkinMaterials.cpp.

#include "Features/DrawcallLimitFix/Integrations/AdvancedSkin/ActorValues.h"
#include "Features/DrawcallLimitFix/Integrations/AdvancedSkin/AdvancedSkin.h"
#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Extensions/ShadingFields.h"
#include "Utils/Zones.h"

#include "Features/Skin.h"

#include <cstdint>

namespace DCLF::Integrations::AdvancedSkin
{
	namespace
	{
		ActorValues& Actors()
		{
			static ActorValues actors;
			return actors;
		}

		void Membership(const Api::ShadingFieldMembership& a_membership)
		{
			auto& actors = Actors();
			for (const auto& change : a_membership.changes) {
				if (change.clear)
					actors.Clear();
				else
					actors.Set(change.slot, change.owner);
			}
		}

		void Capture(Api::ShadingFieldCapture& a_capture)
		{
			DCLF_ZONE("CS.DCLF.Capture.Wetness");
<<<<<<< HEAD
			auto& skin = globals::features::skin;
			const bool wetness = skin.loaded && skin.settings.EnableSkin;
			// The newest publication's geometries. The coordinator's tables are the scene lane's.
			const auto geometry = a_capture.objectGeometry;
			[[maybe_unused]] const auto wetnessStats = Owners().Update([&](std::uint32_t o) -> std::optional<OwnerValues::Value> {
				if (!wetness)
					return OwnerValues::Value{};
				const auto value = skin.GetWetness(o < geometry.size() ? geometry[o] : nullptr);
				return value ? std::optional(OwnerValues::Value{ value->x, value->y, value->z, value->w }) : std::nullopt; }, [&](std::uint32_t o, const auto& row) { a_capture.Put(o, row); });
			TracyPlot("CS.DCLF.Wetness.Actors", static_cast<std::int64_t>(wetnessStats.actors));
			TracyPlot("CS.DCLF.Wetness.ChangedActors", static_cast<std::int64_t>(wetnessStats.changed));
			TracyPlot("CS.DCLF.Wetness.VisitedMeshes", static_cast<std::int64_t>(wetnessStats.visited));
=======
			const auto& skin = globals::features::skin;
			const auto wetness = skin.loaded && skin.settings.EnableSkin ? Skin::HeldWetness() : nullptr;
			Actors().Update([&](const void* a_actor) {
				const auto value = wetness ? wetness->Of(a_actor) : float4{};
				return ActorValues::Value{ value.x, value.y, value.z, value.w }; }, [&](std::uint32_t a_slot, const ActorValues::Value& a_value) { a_capture.Put(a_slot, a_value); });
>>>>>>> r28/s11surf
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterShadingField({ .name = "wetness", .field = Api::ShadingRowField::SkinPerGeometry, .members = Api::EntryClass::ActorOwned, .membership = &Membership, .capture = &Capture });
			InstallMaterials(a_context);
		}
	}

	Api::Feature Integration()
	{
		return { .name = "advanced skin", .install = &Install, .status = [] { return FeatureStatus(globals::features::skin); } };
	}
}
