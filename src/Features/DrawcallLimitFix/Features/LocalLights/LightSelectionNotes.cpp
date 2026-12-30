// What the light selection tells the capture's portal history.

#include "Features/DrawcallLimitFix/Features/LocalLights/LightSelection.h"
#include "Features/DrawcallLimitFix/Features/Portals/Diagnostics/PortalHistory.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalShapes.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"

#include <algorithm>
#include <utility>

namespace DCLF
{
	namespace
	{
		using Engine::At;

		/** @brief The room's index in the graph's list, or -1. */
		std::int32_t RoomIndexIn(const void* a_graph, const void* a_room)
		{
			const auto* rooms = At<const void* const*>(a_graph, PortalShapes::kGraphRooms);
			const std::uint32_t count = rooms ? At<std::uint32_t>(a_graph, PortalShapes::kGraphRoomCount) : 0;
			for (std::uint32_t i = 0; i < count; ++i)
				if (rooms[i] == a_room)
					return static_cast<std::int32_t>(i);
			return -1;
		}

		std::string RoomSetText(std::vector<std::int32_t> a_indices)
		{
			std::ranges::sort(a_indices);
			std::string out;
			for (const auto index : a_indices)
				out += fmt::format("{}{}", out.empty() ? "" : ",", index);
			return out.empty() ? std::string("-") : out;
		}
	}

	void LightSelection::NoteHistory(const std::vector<Candidate>& a_candidates)
	{
		namespace History = Features::Portals::History;
		auto* node = Engine::Global<RE::ShadowSceneNode*>(Engine::Address::kShadowSceneNode);
		const void* graph = node ? At<const void*>(node, PortalShapes::kSceneNodeGraph) : nullptr;
		std::vector<History::LightRow> rows;
		rows.reserve(a_candidates.size() + 1);
		const auto base = [&](const RE::BSLight* a_light, const char* a_kind) {
			History::LightRow row;
			row.sceneFrame = frame.sceneFrame;
			row.light = a_light;
			row.kind = a_kind;
			if (const auto* niLight = a_light->light.get()) {
				row.name = niLight->name.c_str() ? niLight->name.c_str() : "";
				const auto& at = niLight->world.translate;
				row.position = { at.x, at.y, at.z };
				const auto& data = const_cast<RE::NiLight*>(niLight)->GetLightRuntimeData();
				row.radius = data.radius.x;
				row.fade = data.fade;
				row.holding = History::HoldingRooms(at);
			}
			row.strict = a_light->portalStrict;
			row.thisGraph = graph && a_light->portalGraph == graph;
			row.engine = History::EngineRooms(a_light);
			row.portals = a_light->portals.size();
			return row;
		};
		if (frame.sun) {
			auto row = base(frame.sun, "directional (sun)");
			row.verdict = "kept";
			row.maskIndex = const_cast<RE::BSShadowLight*>(frame.sun)->GetRuntimeData().maskIndex;
			rows.push_back(std::move(row));
		}
		for (const auto& candidate : a_candidates) {
			auto* light = const_cast<RE::BSShadowLight*>(candidate.light);
			auto row = base(light, light->GetIsParabolicLight() ? "point" : light->GetIsFrustumLight() ? "spot" :
																		light->GetIsDirectionalLight() ? "directional" :
																										 "?");
			row.verdict = candidate.verdict;
			// A light not walked this selection still has its last walk's entry.
			if (candidate.walked) {
				if (const auto it = lightRooms.find(light); it != lightRooms.end()) {
					row.walk = it->second.walk;
					row.walkUnbound = it->second.visibleUnbound;
					for (const void* room : it->second.rooms)
						row.walked.push_back(RoomIndexIn(graph, room));
				}
			}
			if (candidate.kept) {
				row.slot = candidate.slot;
				row.maskIndex = light->GetRuntimeData().maskIndex;
			}
			rows.push_back(std::move(row));
		}
		History::NoteSelection(std::move(rows));
		// The plain portal-strict lights, which Light Limit Fix gates by their engine rooms: a line when a light's rooms change.
		if (!node)
			return;
		for (const auto& pointer : node->GetRuntimeData().activeLights) {
			const auto* light = pointer.get();
			if (!light || !light->portalStrict)
				continue;
			auto engine = History::EngineRooms(light);
			if (!History::StrictLightChanged(light, engine))
				continue;
			const auto* niLight = light->light.get();
			std::string line = fmt::format("plain {} '{}'", fmt::ptr(light), niLight && niLight->name.c_str() ? niLight->name.c_str() : "");
			std::vector<std::int32_t> holding;
			if (niLight) {
				const auto& at = niLight->world.translate;
				holding = History::HoldingRooms(at);
				line += fmt::format(" at ({:.0f} {:.0f} {:.0f}) r {:.0f}", at.x, at.y, at.z, const_cast<RE::NiLight*>(niLight)->GetLightRuntimeData().radius.x);
			}
			const bool none = !holding.empty() && std::ranges::none_of(holding, [&](std::int32_t a_room) { return std::ranges::find(engine, a_room) != engine.end(); });
			line += fmt::format(": engine rooms {}, portals {}, graph {}; holding {}{}", RoomSetText(engine), light->portals.size(),
				light->portalGraph == graph ? "this" : "other", RoomSetText(holding), none ? " <- NOT-HOLDING" : "");
			History::NoteStrictLight(light, frame.sceneFrame, std::move(engine), std::move(line));
		}
	}
}
