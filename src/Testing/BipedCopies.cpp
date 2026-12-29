// The test runner's "biped-copies" command. The engine attaches an addon once per biped slot that its armour shares with it, so one
// outfit can have several copies in the same place. The command lists the copies, or hides all but one of them.
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "SceneRenderer/Scene/FrameView/FrameView.h"
#	include "SceneRenderer/Scene/Model/Tables.h"
#	include "Snapshot/EngineReads.h"

#	include <cstdlib>
#	include <map>
#	include <tuple>
#	include <unordered_map>

namespace Testing
{
	namespace
	{
		using Tables = DCLF::SceneTables;
		using SlotOf = std::unordered_map<const RE::BSGeometry*, std::uint32_t>;

		/** @brief The partitions of a shape's skin as "<body part>:<shown>", and whether its skin is drawn at all. */
		std::string PartitionText(const RE::BSGeometry& a_shape)
		{
			auto* const skin = netimmerse_cast<RE::BSDismemberSkinInstance*>(a_shape.GetGeometryRuntimeData().skinInstance.get());
			if (!skin)
				return "none";
			const auto& data = skin->GetRuntimeData();
			std::string text = data.unk98 ? "drawn" : "not drawn";
			for (std::int32_t i = 0; i < data.numPartitions; ++i)
				text += fmt::format(" {}:{}", data.partitions[i].slot, data.partitions[i].visible ? 1 : 0);
			return text;
		}

		/** @brief The mean position of a skin's bones, in game units. Copies that a physics mod moves apart differ in it. */
		RE::NiPoint3 BoneCentre(const RE::BSGeometry& a_shape)
		{
			RE::NiPoint3 sum;
			const auto* const skin = a_shape.GetGeometryRuntimeData().skinInstance.get();
			const auto count = skin && skin->skinData ? skin->skinData->GetBoneCount() : 0;
			for (std::uint32_t i = 0; i < count; ++i)
				if (const auto* const world = skin->boneWorldTransforms ? skin->boneWorldTransforms[i] : nullptr)
					sum += world->translate / static_cast<float>(count);
			return sum;
		}

		void LogShapes(const RE::BIPOBJECT& a_object, const Tables* a_tables, const SlotOf& a_slots)
		{
			RE::BSVisit::TraverseScenegraphGeometries(a_object.partClone.get(), [&](RE::BSGeometry* a_shape) {
				const auto& runtime = a_shape->GetGeometryRuntimeData();
				auto* const lighting = netimmerse_cast<RE::BSLightingShaderProperty*>(runtime.shaderProperty.get());
				const auto* const material = lighting ? static_cast<const RE::BSLightingShaderMaterialBase*>(lighting->material) : nullptr;  // lifetime-ok: the live property holds it, on the game thread
				const auto* const diffuse = material ? material->diffuseTexture.get() : nullptr;
				const auto slot = a_slots.find(a_shape);
				const bool held = a_tables && slot != a_slots.end();
				const auto bones = BoneCentre(*a_shape);
				logger::info("[TEST] biped-copies:     '{}' object slot {} pipeline {} feature {} alpha {} diffuse '{}' partitions {} bones ({:.2f} {:.2f} {:.2f})", a_shape->name.c_str(),
					held ? static_cast<std::int64_t>(slot->second) : -1, held ? static_cast<std::int64_t>(a_tables->draws[slot->second].pipelineIndex) : -1,
					material ? static_cast<int>(material->GetFeature()) : -1, runtime.alphaProperty ? fmt::format("{:#x}", runtime.alphaProperty->alphaFlags) : "-",
					diffuse ? diffuse->name.c_str() : "", PartitionText(*a_shape), bones.x, bones.y, bones.z);
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}

		/** @brief The part's place among its parent's children, or -1. The engine draws the later of two equal passes first. */
		int ChildIndex(const RE::NiAVObject& a_part)
		{
			if (a_part.parent)
				for (int i = 0; const auto& child : a_part.parent->GetChildren()) {
					if (child.get() == &a_part)
						return i;
					++i;
				}
			return -1;
		}

		/** @brief Lists an actor's addons that have more than one copy, or all of them. With a_keep, hides every other copy. */
		void Visit(RE::Actor& a_actor, const RE::BSTSmartPointer<RE::BipedAnim>& a_biped, const char* a_which, bool a_all, int a_keep, const Tables* a_tables, const SlotOf& a_slots)
		{
			if (!a_biped)
				return;
			std::map<std::tuple<const RE::TESForm*, const RE::TESObjectARMA*, const RE::TESModel*>, std::vector<std::uint32_t>> parts;
			for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i)
				if (const auto& object = a_biped->objects[i]; object.item && object.addon && object.partClone && object.item->IsArmor())
					parts[{ object.item, object.addon, object.part }].push_back(i);
			for (const auto& [part, slots] : parts) {
				if (slots.size() < 2 && !a_all)
					continue;
				logger::info("[TEST] biped-copies: {:08X} {} item {:08X} addon {:08X} copies {}", a_actor.GetFormID(), a_which, std::get<0>(part)->GetFormID(), std::get<1>(part)->GetFormID(), slots.size());
				for (std::size_t i = 0; i < slots.size(); ++i) {
					auto& object = a_biped->objects[slots[i]];
					if (a_keep >= 0 && slots.size() > 1)
						object.partClone->SetAppCulled(static_cast<std::size_t>(a_keep) != std::min(i, std::size_t(1)));
					logger::info("[TEST] biped-copies:   biped slot {} child {} copy {} skin {:08X} hidden {}", slots[i] + 30, ChildIndex(*object.partClone), static_cast<const void*>(object.partClone.get()),
						object.skinTexture ? object.skinTexture->GetFormID() : 0, object.partClone->GetAppCulled());
					LogShapes(object, a_tables, a_slots);
				}
			}
		}

		void Run(const std::string& a_arg)
		{
			auto* const player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
			if (!player)
				return;
			const auto tables = DCLF::Scene::FrameView::Get().AcceptedTables();
			SlotOf slots;
			if (tables)
				for (std::uint32_t slot = 0; slot < tables->objectGeometry.size() && slot < tables->draws.size(); ++slot)
					if (tables->objectGeometry[slot])
						slots.emplace(tables->objectGeometry[slot], slot);
			const int keep = a_arg.starts_with("keep:") ? std::atoi(a_arg.c_str() + 5) : -1;
			logger::info("[TEST] biped-copies {}: player female {} race {:08X}", a_arg, player->GetActorBase() && player->GetActorBase()->IsFemale(), player->GetRace() ? player->GetRace()->GetFormID() : 0);
			Visit(*player, player->GetBiped(false), "third person", true, keep, tables.get(), slots);
			Visit(*player, player->GetBiped(true), "first person", false, keep, tables.get(), slots);
			if (auto* const lists = CS_ENGINE_READ(Data, Other, RE::ProcessLists::GetSingleton()))
				for (auto& handle : lists->highActorHandles)
					if (const auto actor = handle.get(); actor && !actor->IsPlayerRef())
						Visit(*actor, actor->GetBiped(), "loaded", false, -1, tables.get(), slots);
		}
	}

	void RegisterBipedCopiesCommand()
	{
		RegisterCommand("biped-copies", [](const std::string& a_arg, std::string&) {
			AddTask([a_arg] { Run(a_arg); });
			return true;
		});
	}
}

#endif
