// The test runner's "tint" command: effect data put on an object's Lighting properties with no engine effect behind it, as plugins that
// highlight a selection do (CommonLib's NiAVObject::TintScenegraph), and taken off again.
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"

namespace Testing
{
	namespace
	{
		enum class Way
		{
			Asked,     // the property is asked whether it accepts the data, and the store is inlined: TintScenegraph
			Setter,    // the engine's setter, which nothing asks before
			Reported,  // a bare store, then SceneWriterFramework's report
		};

		// The main thread's: the reference each target name was when it was tinted, so a clear takes the same one.
		std::map<std::string, RE::FormID> g_tinted;

		/** @brief The nearest static in front of the player. */
		RE::TESObjectREFR* NearestStatic(RE::PlayerCharacter& a_player, RE::TES& a_tes)
		{
			const RE::NiPoint3 ahead{ std::sin(a_player.GetAngleZ()), std::cos(a_player.GetAngleZ()), 0.0f };
			RE::TESObjectREFR* nearest = nullptr;
			float best = 4000.0f;
			a_tes.ForEachReferenceInRange(&a_player, best, [&](RE::TESObjectREFR* a_reference) {
				auto* root = a_reference && a_reference != &a_player ? a_reference->Get3D() : nullptr;
				const auto* base = root ? a_reference->GetBaseObject() : nullptr;
				if (!base || root->GetAppCulled() || !base->Is(RE::FormType::Static))
					return RE::BSContainer::ForEachResult::kContinue;
				const auto to = root->worldBound.center - a_player.GetPosition();
				const float distance = to.Length();
				const bool sized = root->worldBound.radius > 60.0f && root->worldBound.radius < 600.0f;
				if (sized && distance < best && to.Dot(ahead) > 0.85f * distance) {
					best = distance;
					nearest = a_reference;
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			return nearest;
		}

		/** @brief The target's 3D: the first-person weapon's node, the reference tinted before (a_clear), or the nearest. */
		RE::NiAVObject* Target(const std::string& a_target, bool a_clear)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* tes = RE::TES::GetSingleton();                 // engine-read: a main thread task of the test runner
			if (!player || !tes)
				return nullptr;
			if (a_target == "weapon") {
				auto* root = player->Get3D(true);
				return root ? root->GetObjectByName("WEAPON") : nullptr;
			}
			RE::TESObjectREFR* reference = a_clear           ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g_tinted[a_target]) :
			                               a_target == "npc" ? NearestNpc() :
			                                                   NearestStatic(*player, *tes);
			if (reference)
				g_tinted[a_target] = reference->GetFormID();
			return reference ? reference->Get3D() : nullptr;
		}

		void Store(RE::NiAVObject& a_root, const RE::BSTSmartPointer<RE::BSEffectShaderData>& a_data, Way a_way, std::uint32_t& a_stored, std::uint32_t& a_seen)
		{
			using Setter = void(RE::BSShaderProperty*, RE::BSEffectShaderData*);
			static REL::Relocation<Setter> setter{ REL::RelocationID(16981, 17356) };
			RE::BSVisit::TraverseScenegraphGeometries(&a_root, [&](RE::BSGeometry* a_geometry) {
				auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(a_geometry->GetGeometryRuntimeData().shaderProperty.get());
				if (!property)
					return RE::BSVisit::BSVisitControl::kContinue;
				++a_seen;
				// Only a tint is asked for: a clear of the same plugin stores null at once.
				if (a_way == Way::Asked && a_data && !property->AcceptsEffectData())
					return RE::BSVisit::BSVisitControl::kContinue;
				if (a_way == Way::Setter)
					setter(property, a_data.get());
				else
					property->SetEffectShaderData(a_data);
				if (const auto* api = a_way == Way::Reported ? SceneRenderer::SceneWriter::Api() : nullptr)
					api->NotifyWritten(a_geometry, SWF_FIELD_MATERIAL);
				++a_stored;
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}

		void Tint(const std::string& a_target, Way a_way, bool a_clear)
		{
			auto* root = Target(a_target, a_clear);
			if (!root) {
				logger::error("[TEST] tint: no target '{}'", a_target);
				return;
			}
			RE::BSTSmartPointer<RE::BSEffectShaderData> data;
			if (!a_clear) {
				data.reset(new RE::BSEffectShaderData());
				data->fillColor = { 0.0f, 1.0f, 0.2f, 0.6f };
				data->baseTexture = RE::BSGraphics::State::GetSingleton()->GetRuntimeData().defaultTextureWhite;  // engine-read: a main thread task of the test runner
			}
			std::uint32_t stored = 0, seen = 0;
			Store(*root, data, a_way, stored, seen);
			logger::info("[TEST] tint: {} '{}' ({}): {} of {} Lighting shapes", a_clear ? "cleared" : "tinted", root->name.c_str(), a_target, stored, seen);
		}

		/** @brief <static|npc|weapon>,<asked|setter|reported>[,clear] */
		bool Start(const std::string& a_arg, std::string& a_error)
		{
			char target[16]{}, way[16]{}, clear[16]{};
			const int read = std::sscanf(a_arg.c_str(), "%15[^,],%15[^,],%15s", target, way, clear);
			const std::string_view targetName = target, wayName = way;
			const bool known = (targetName == "static" || targetName == "npc" || targetName == "weapon") &&
			                   (wayName == "asked" || wayName == "setter" || wayName == "reported");
			if (read < 2 || !known || (read == 3 && std::string_view(clear) != "clear")) {
				a_error = fmt::format("'{}' is not <static|npc|weapon>,<asked|setter|reported>[,clear]", a_arg);
				return false;
			}
			const Way chosen = wayName == "asked" ? Way::Asked : wayName == "setter" ? Way::Setter :
			                                                                           Way::Reported;
			AddTask([name = std::string(targetName), chosen, cleared = read == 3] { Tint(name, chosen, cleared); });
			return true;
		}
	}

	void RegisterTintCommand()
	{
		RegisterCommand("tint", Start);
	}
}

#endif
