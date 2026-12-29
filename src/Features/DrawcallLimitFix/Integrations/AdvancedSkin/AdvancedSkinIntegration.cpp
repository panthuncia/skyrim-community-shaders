// Advanced Skin's wetness field. Its material table is in SkinMaterials.cpp.

#include "Features/DrawcallLimitFix/Integrations/AdvancedSkin/AdvancedSkin.h"
#include "Features/DrawcallLimitFix/Integrations/AdvancedSkin/OwnerValues.h"
#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "SceneRenderer/Extensions/ShadingFields.h"
#include "Utils/Zones.h"

#include "Features/Skin.h"

#include <cstdint>
#include <optional>

namespace DCLF::Integrations::AdvancedSkin
{
	namespace
	{
		OwnerValues& Owners()
		{
			static OwnerValues owners;
			return owners;
		}

		// The last capture's counts, for the diagnostic capture.
		OwnerValues::Stats lastStats;

		void Membership(const Api::ShadingFieldMembership& a_membership)
		{
			auto& owners = Owners();
			for (const auto& change : a_membership.changes) {
				if (change.clear)
					owners.Clear();
				else
					owners.Set(change.slot, change.group, change.identity);
			}
		}

		void Capture(Api::ShadingFieldCapture& a_capture)
		{
			DCLF_ZONE("CS.DCLF.Capture.Wetness");
			auto& skin = globals::features::skin;
			const bool wetness = skin.loaded && skin.settings.EnableSkin;
			// The newest publication's geometries. The coordinator's tables are the scene lane's.
			const auto geometry = a_capture.objectGeometry;
			const auto wetnessStats = Owners().Update([&](std::uint32_t o) -> std::optional<OwnerValues::Value> {
				if (!wetness)
					return OwnerValues::Value{};
				const auto value = skin.GetWetness(o < geometry.size() ? geometry[o] : nullptr);
				return value ? std::optional(OwnerValues::Value{ value->x, value->y, value->z, value->w }) : std::nullopt; }, [&](std::uint32_t o, const auto& row) { a_capture.Put(o, row); });
			lastStats = wetnessStats;
			TracyPlot("CS.DCLF.Wetness.Actors", static_cast<std::int64_t>(wetnessStats.actors));
			TracyPlot("CS.DCLF.Wetness.ChangedActors", static_cast<std::int64_t>(wetnessStats.changed));
			TracyPlot("CS.DCLF.Wetness.VisitedMeshes", static_cast<std::int64_t>(wetnessStats.visited));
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

	std::vector<std::string> GrowthLines()
	{
		const auto& owners = Owners();
		std::vector<std::string> lines{ fmt::format("advanced skin wetness groups {}", owners.GroupCount()),
			fmt::format("advanced skin wetness slots {}", owners.SlotCount()),
			fmt::format("advanced skin wetness last capture actors {}, changed {}, visited {}, members {}", lastStats.actors, lastStats.changed, lastStats.visited,
				lastStats.members) };
		for (auto& line : MaterialGrowthLines())
			lines.push_back(std::move(line));
		return lines;
	}
}
