// The test runner's "plain-hidden" command: stores the hidden bit of one object as CommonLib's SetAppCulled does in a plugin, which nothing in
// SceneWriterFramework sees. Only DCLF's hidden sweep finds such a store.
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

namespace Testing
{
	namespace
	{
		// The main thread's. What was hidden last, to be shown again.
		RE::FormID g_static = 0;
		std::string g_body;

		void Store(RE::NiAVObject* a_object, bool a_hidden, std::string_view a_what)
		{
			if (!a_object) {
				logger::error("[TEST] plain-hidden: no {}", a_what);
				return;
			}
			logger::info("[TEST] plain-hidden: {} '{}' {} plainly, the bit was {}", a_what, a_object->name.c_str(), a_hidden ? "hidden" : "shown", a_object->GetAppCulled());
			a_object->SetAppCulled(a_hidden);
		}

		/** @brief The object of a_name in the player's 3D, or for "body" the largest skinned shape, RaceMenu's overlays ("[Ovl", "[SOvl") left out. */
		RE::NiAVObject* PlayerPart(bool a_firstPerson, std::string_view a_name)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* root = player ? player->Get3D1(a_firstPerson) : nullptr;
			if (!root)
				return nullptr;
			if (a_name != "body")
				return root->GetObjectByName(RE::BSFixedString(a_name));
			RE::NiAVObject* largest = nullptr;
			RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
				if (a_geometry->GetGeometryRuntimeData().skinInstance && !std::string_view(a_geometry->name.c_str()).contains("Ovl") && (!largest || a_geometry->worldBound.radius > largest->worldBound.radius))
					largest = a_geometry;
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return largest;
		}

		/** @brief The static that covers the most of the view ahead of the player, near ones that would hold the camera and those off its middle left out. */
		RE::NiPointer<RE::TESObjectREFR> StaticAhead()
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* tes = RE::TES::GetSingleton();                 // engine-read: a main thread task of the test runner
			RE::NiPointer<RE::TESObjectREFR> best;
			if (!player || !tes)
				return best;
			const float yaw = player->GetAngleZ();
			const RE::NiPoint3 ahead{ std::sin(yaw), std::cos(yaw), 0.0f };
			float most = 0.0f;
			tes->ForEachReferenceInRange(player, 3000.0f, [&](RE::TESObjectREFR* a_reference) {
				auto* base = a_reference ? a_reference->GetBaseObject() : nullptr;
				auto* root = base && base->Is(RE::FormType::Static) && !base->IsMarker() ? a_reference->Get3D() : nullptr;
				if (root && !root->GetAppCulled()) {
					const auto offset = root->worldBound.center - player->GetPosition();
					const float distance = offset.Length();
					const float size = distance > 0.0f ? root->worldBound.radius / distance : 0.0f;
					if (distance > 400.0f && size < 2.0f && size > most && offset.Dot(ahead) > 0.96f * distance) {
						most = size;
						best.reset(a_reference);
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			return best;
		}

		/** @brief <player|player-first>,<name|body>,<hide|show> | static,<hide|show> */
		bool Start(const std::string& a_arg, std::string& a_error)
		{
			const auto last = a_arg.rfind(',');
			const std::string mode = last == std::string::npos ? std::string{} : a_arg.substr(last + 1);
			const std::string what = a_arg.substr(0, last);
			if (mode == "hide" || mode == "show") {
				const bool hide = mode == "hide";
				if (what == "static") {
					AddTask([hide] {
						if (hide) {
							const auto ahead = StaticAhead();
							g_static = ahead ? ahead->GetFormID() : 0;
						}
						const auto* reference = RE::TESForm::LookupByID<RE::TESObjectREFR>(g_static);
						Store(reference ? reference->Get3D() : nullptr, hide, "static");
						logger::info("[TEST] plain-hidden: the static is {:08X}", g_static);
					});
					return true;
				}
				for (const auto& [prefix, first] : { std::pair{ std::string_view("player,"), false }, std::pair{ std::string_view("player-first,"), true } })
					if (what.starts_with(prefix) && what.size() > prefix.size()) {
						AddTask([hide, first, name = what.substr(prefix.size())] {
							const bool shown = !hide && name == "body" && !g_body.empty();
							auto* part = PlayerPart(first, shown ? std::string_view(g_body) : std::string_view(name));
							Store(part, hide, first ? "first-person part" : "part");
							g_body = part ? part->name.c_str() : "";
						});
						return true;
					}
			}
			a_error = fmt::format("'{}' is not <player|player-first>,<object name|body>,<hide|show> or static,<hide|show>", a_arg);
			return false;
		}
	}

	void RegisterPlainHiddenCommand()
	{
		RegisterCommand("plain-hidden", Start);
	}
}

#endif
