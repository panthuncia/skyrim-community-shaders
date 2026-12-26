// The test runner's "ck-markers" command: shows and hides the editor's markers in game as a debug menu plugin does. The engine hides
// marker references and "EditorMarker" nodes as they load. Such a plugin clears the hidden bit of those, and attaches marker models to
// references that have none: lights, sounds and idle markers.
// "plain" makes the stores as CommonLib's SetAppCulled and SetAlphaBlending do, which nothing in SceneWriterFramework sees. "swf" makes the same ones
// through its Write and NotifyWritten, as docs/development/mod-compatibility.md asks.
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#	include "SceneRenderer/EngineAccess/EngineReleases.h"
#	include "SceneRenderer/Scene/FrameView/FrameView.h"
#	include "Snapshot/Holders.h"

namespace Testing
{
	namespace
	{
		const char* const kAttachedName = "CkMarkerVis";

		struct Shown
		{
			RE::NiPointer<RE::TESObjectREFR> reference;  // holder: Testing.CkMarkers
			bool cullNode = false;                       // the reference's own 3D was shown, not only a model attached to it
		};

		// The main thread's.
		std::vector<Shown> g_shown;
		RE::BSEffectShaderMaterial* g_bulbMaterial = nullptr;

		namespace H = ::Snapshot::Holders;
		[[maybe_unused]] const bool g_shownHolders = H::Register({ .name = "Testing.CkMarkers", .bound = H::Bound::World, .side = H::Side::Game, .count = [] { return H::Count{ .items = g_shown.size() }; }, .holds = "a reference whose markers the test command shows", .end = [] {
				if (!g_shown.empty())
					SceneRenderer::EngineReleases::PushOwner(std::make_shared<std::vector<Shown>>(std::exchange(g_shown, {}))); }, .endSide = H::Side::Game, .order = H::EndOrder::Default });

		/** @brief The stores of one command, plain or through SceneWriterFramework. */
		class Writer
		{
		public:
			explicit Writer(bool a_swf) :
				api(a_swf ? SceneRenderer::SceneWriter::Api() : nullptr) {}

			void Hidden(RE::NiAVObject& a_object, bool a_hidden)
			{
				changed += a_object.GetAppCulled() != a_hidden;
				if (api)
					api->Write(SWF_WRITE_HIDDEN, &a_object, a_hidden ? 1 : 0);
				else
					a_object.SetAppCulled(a_hidden);
			}

			/** @brief An "EditorMarker" below a_root and a_root itself, or without one the whole tree. */
			void HiddenMarker(RE::NiNode& a_root, bool a_hidden)
			{
				if (auto* marker = a_root.GetObjectByName("EditorMarker")) {
					Hidden(*marker, a_hidden);
					if (!a_hidden || a_root.GetChildren().size() == 1)
						Hidden(a_root, a_hidden);
					return;
				}
				RE::BSVisit::TraverseScenegraphObjects(&a_root, [&](RE::NiAVObject* a_object) {
					Hidden(*a_object, a_hidden);
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}

			/** @brief An attached shape made an alpha tested one. */
			void AlphaTested(RE::BSGeometry& a_geometry, std::uint8_t a_threshold)
			{
				auto* alpha = a_geometry.GetGeometryRuntimeData().alphaProperty.get();
				if (!alpha)
					return;
				if (api) {
					constexpr std::uint16_t kBlend = 1u << 0, kTest = 1u << 9;
					api->Write(SWF_WRITE_ALPHA_FLAGS, alpha, static_cast<std::uint16_t>((alpha->alphaFlags & ~kBlend) | kTest));
					alpha->alphaThreshold = a_threshold;
					api->NotifyWritten(&a_geometry, SWF_FIELD_PROPERTIES);
				} else {
					alpha->SetAlphaBlending(false);
					alpha->SetAlphaTesting(true);
					alpha->alphaThreshold = a_threshold;
				}
			}

			std::uint32_t changed = 0;

		private:
			const SWF_Api* api;
		};

		RE::NiPointer<RE::NiNode> CloneOf(const char* a_path)
		{
			RE::NiPointer<RE::NiNode> model;
			const RE::BSModelDB::DBTraits::ArgsType args;
			if (RE::BSModelDB::Demand(a_path, model, args) != RE::BSResource::ErrorCode::kNone || !model) {
				logger::error("[TEST] ck-markers: no model '{}'", a_path);
				return nullptr;
			}
			auto* clone = static_cast<RE::NiAVObject*>(model->Clone());
			return RE::NiPointer<RE::NiNode>(clone ? clone->AsNode() : nullptr);
		}

		void Attach(RE::NiNode& a_parent, RE::NiNode& a_child)
		{
			if (RE::TaskQueueInterface::ShouldUseTaskQueue())
				RE::TaskQueueInterface::GetSingleton()->QueueNodeAttach(&a_child, &a_parent);
			else
				a_parent.AttachChild(&a_child, true);
		}

		RE::NiNode* StaticNodeOf(const RE::TESObjectREFR& a_reference)
		{
			auto* cell = a_reference.GetParentCell();
			auto* loaded = cell ? cell->GetRuntimeData().loadedData : nullptr;
			auto* root = loaded ? loaded->cell3D.get() : nullptr;
			auto* child = root && root->GetChildren().size() > 3 ? root->GetChildren()[3].get() : nullptr;
			return child ? child->AsNode() : nullptr;
		}

		/** @brief The reference's 3D, made from its marker model when it has none. The model is hidden whole before it is attached. */
		RE::NiNode* NodeOf(RE::TESObjectREFR& a_reference, RE::TESBoundObject& a_base)
		{
			if (auto* root = a_reference.Get3D())
				return root->AsNode();
			const char* path = nullptr;
			if (a_base.Is(RE::FormType::Sound))
				path = "marker_sound.nif";
			else if (auto* idle = a_base.As<RE::BGSIdleMarker>())
				path = idle->GetModel();
			if (!path || !*path)
				return nullptr;
			auto* cellNode = StaticNodeOf(a_reference);
			const auto node = cellNode ? CloneOf(path) : nullptr;
			if (!node)
				return nullptr;
			a_reference.Set3D(node.get(), true);
			a_reference.Update3DPosition(true);
			node->CullNode(true);
			if (!node->parent)
				Attach(*cellNode, *node);
			return node.get();
		}

		/** @brief A light's bulb on its node, with a material of its own at the opacity and alpha test such a plugin gives it. */
		bool AttachBulb(RE::TESObjectREFR& a_reference, const RE::TESObjectLIGH& a_light, RE::NiNode& a_node, bool a_tested, Writer& a_writer)
		{
			for (const auto& child : a_node.GetChildren())
				if (child && child->name == kAttachedName)
					return false;
			const bool shadow = a_light.data.flags.any(RE::TES_LIGHT_FLAGS::kOmniShadow);
			const auto bulb = CloneOf(shadow ? "marker_lightshadow.nif" : "marker_light.nif");
			if (!bulb)
				return false;
			bulb->name = kAttachedName;
			Attach(a_node, *bulb);
			a_reference.InitNonNPCAnimation(*bulb);
			a_node.UpdateWorldBound();
			auto* object = bulb->GetObjectByName(shadow ? "marker_lightshadow:0" : "marker_light:0");
			auto* shape = object ? object->AsGeometry() : nullptr;
			auto* property = shape ? netimmerse_cast<RE::BSEffectShaderProperty*>(shape->GetGeometryRuntimeData().shaderProperty.get()) : nullptr;
			if (!property || !property->material)
				return true;
			if (!g_bulbMaterial) {
				g_bulbMaterial = static_cast<RE::BSEffectShaderMaterial*>(property->material->Create());
				g_bulbMaterial->CopyMembers(property->material);
			}
			property->lastRenderPassState = std::numeric_limits<std::int32_t>::max();
			property->SetMaterial(g_bulbMaterial, true);
			property->SetupGeometry(shape);
			property->FinishSetupGeometry(shape);
			// Debug Menu's opacity at 75 of 100, its default, and at 100, where it also turns the alpha test on.
			property->SetMaterialAlpha(a_tested ? 2.25f : 1.6875f);
			if (a_tested)
				a_writer.AlphaTested(*shape, 40);
			return true;
		}

		/** @brief One line a shape, for a marker that is not drawn: what decides its pass, its fade node's fade, and its phases in DCLF's set. */
		void Describe(const RE::TESObjectREFR& a_reference)
		{
			auto* root = a_reference.Get3D();
			if (!root)
				return;
			const auto set = SceneRenderer::Scene::FrameView::Get().FrameClaims();
			RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
				const auto pending = set ? set->pending.find(a_geometry) : decltype(set->pending.end()){};
				const auto& data = a_geometry->GetGeometryRuntimeData();
				const auto* property = data.shaderProperty.get();
				const auto* alpha = data.alphaProperty.get();
				const auto* fade = property ? property->fadeNode : nullptr;
				bool hidden = false;
				for (const RE::NiAVObject* at = a_geometry; at; at = at->parent)
					hidden = hidden || at->GetAppCulled();
				logger::info("[TEST] ck-markers {:08X} '{}': hidden {}, shader {}, alpha flags {:#x} threshold {}, fade node '{}' fade {:.2f}, bound {:.0f} at {:.0f} {:.0f} {:.0f}, DCLF phases {:02X} pending {:02X}", a_reference.GetFormID(),
					a_geometry->name.c_str(), hidden, property != nullptr, alpha ? alpha->alphaFlags : 0u, alpha ? alpha->alphaThreshold : 0u,
					fade ? fade->name.c_str() : "", fade ? fade->GetRuntimeData().currentFade : -1.0f, a_geometry->worldBound.radius, a_geometry->worldBound.center.x, a_geometry->worldBound.center.y, a_geometry->worldBound.center.z,
					set ? set->PhasesOf(a_geometry) : 0, set && pending != set->pending.end() ? pending->second : 0);
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}

		void Show(float a_radius, bool a_swf, bool a_tested)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* tes = RE::TES::GetSingleton();                 // engine-read: a main thread task of the test runner
			if (!player || !tes)
				return;
			std::vector<RE::NiPointer<RE::TESObjectREFR>> found;
			tes->ForEachReferenceInRange(player, a_radius, [&](RE::TESObjectREFR* a_reference) {
				if (a_reference && !a_reference->As<RE::Actor>() && std::ranges::find(g_shown, a_reference, [](const auto& a_entry) { return a_entry.reference.get(); }) == g_shown.end())
					found.emplace_back(a_reference);
				return RE::BSContainer::ForEachResult::kContinue;
			});
			Writer writer(a_swf);
			std::uint32_t bulbs = 0, nodes = 0;
			for (const auto& reference : found) {
				auto* base = reference->GetBaseObject();
				if (!base || reference->IsDisabled())
					continue;
				if (auto* light = base->As<RE::TESObjectLIGH>()) {
					auto* root = reference->Get3D();
					if (auto* node = root ? root->AsNode() : nullptr; node && AttachBulb(*reference, *light, *node, a_tested, writer)) {
						++bulbs;
						g_shown.push_back({ reference, false });
					}
					continue;
				}
				auto* node = NodeOf(*reference, *base);
				if (!node || (!base->IsMarker() && !base->Is(RE::FormType::Sound, RE::FormType::IdleMarker) && !node->GetObjectByName("EditorMarker")))
					continue;
				writer.HiddenMarker(*node, false);
				++nodes;
				g_shown.push_back({ reference, true });
			}
			logger::info("[TEST] ck-markers: shown {} markers and {} light bulbs of {} references, {} hidden bits changed, {}", nodes, bulbs, found.size(), writer.changed,
				a_swf ? "through SceneWriterFramework" : "stored plainly");
		}

		void Hide(bool a_swf)
		{
			Writer writer(a_swf);
			for (const auto& [reference, cullNode] : g_shown) {
				auto* root = reference->Get3D();
				auto* node = root ? root->AsNode() : nullptr;
				if (!node)
					continue;
				auto& children = node->GetChildren();
				for (std::uint32_t i = 0; i < children.size(); ++i)
					if (children[static_cast<std::uint16_t>(i)] && children[static_cast<std::uint16_t>(i)]->name == kAttachedName)
						node->DetachChildAt(i);
				if (cullNode)
					writer.HiddenMarker(*node, true);
			}
			logger::info("[TEST] ck-markers: hid {} references, {} hidden bits changed, {}", g_shown.size(), writer.changed, a_swf ? "through SceneWriterFramework" : "stored plainly");
			g_shown.clear();
		}

		/** @brief A row of one marker of each kind, a_distance ahead of the player at a_height over their feet. */
		void Place(float a_distance, float a_height)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* data = RE::TESDataHandler::GetSingleton();     // engine-read: a main thread task of the test runner
			if (!player || !data)
				return;
			std::vector<RE::TESBoundObject*> bases;
			// XMarker, XMarkerHeading, a critter landing marker and a wall lean marker: two whole markers, two with an EditorMarker shape.
			for (const RE::FormID id : { 0x3Bu, 0x34u, 0x22201u, 0x52FF5u })
				bases.push_back(RE::TESForm::LookupByID<RE::TESBoundObject>(id));
			const auto first = [&]<class T>(std::type_identity<T>, auto&& a_takes) {
				for (auto* form : data->GetFormArray<T>())
					if (form && a_takes(*form)) {
						bases.push_back(form);
						return;
					}
				bases.push_back(nullptr);
			};
			first(std::type_identity<RE::BGSIdleMarker>{}, [](const RE::BGSIdleMarker& a_form) { return a_form.GetModel() && *a_form.GetModel(); });
			first(std::type_identity<RE::TESSound>{}, [](const RE::TESSound&) { return true; });
			constexpr auto kShadow = RE::TES_LIGHT_FLAGS::kOmniShadow;
			const auto plainLight = [](const RE::TESObjectLIGH& a_form) {
				return !a_form.CanBeCarried() && (!a_form.GetModel() || !*a_form.GetModel()) && a_form.data.flags.none(RE::TES_LIGHT_FLAGS::kSpotShadow, RE::TES_LIGHT_FLAGS::kHemiShadow);
			};
			first(std::type_identity<RE::TESObjectLIGH>{}, [&](const RE::TESObjectLIGH& a_form) { return plainLight(a_form) && a_form.data.flags.none(kShadow); });
			first(std::type_identity<RE::TESObjectLIGH>{}, [&](const RE::TESObjectLIGH& a_form) { return plainLight(a_form) && a_form.data.flags.any(kShadow); });

			const float yaw = player->GetAngleZ();
			const RE::NiPoint3 ahead{ std::sin(yaw), std::cos(yaw), 0.0f }, right{ std::cos(yaw), -std::sin(yaw), 0.0f };
			const RE::NiPoint3 centre = player->GetPosition() + ahead * a_distance + RE::NiPoint3{ 0.0f, 0.0f, a_height };
			for (std::size_t i = 0; i < bases.size(); ++i) {
				const auto reference = bases[i] ? player->PlaceObjectAtMe(bases[i], false) : nullptr;
				if (!reference) {
					logger::error("[TEST] ck-markers: nothing placed in slot {}", i);
					continue;
				}
				reference->SetPosition(centre + right * ((static_cast<float>(i) - 0.5f * static_cast<float>(bases.size() - 1)) * 70.0f));
				// The game loads no 3D for a marker made this way.
				if (!reference->Get3D())
					reference->Load3D(false);
				logger::info("[TEST] ck-markers: slot {} is {:08X}, base {:08X} (form type {}), 3D {}", i, reference->GetFormID(), bases[i]->GetFormID(),
					static_cast<std::uint32_t>(bases[i]->GetFormType()), reference->Get3D() != nullptr);
			}
		}

		/** @brief place,<distance>,<height> | show,<radius>,<plain|swf>[,tested] | hide,<plain|swf> | describe */
		bool StartMarkers(const std::string& a_arg, std::string& a_error)
		{
			float distance = 0.0f, height = 0.0f;
			char mode[16]{}, bulb[16]{};
			const auto known = [&] { return std::string_view(mode) == "plain" || std::string_view(mode) == "swf"; };
			if (std::sscanf(a_arg.c_str(), "place,%f,%f", &distance, &height) == 2) {
				AddTask([=] { Place(distance, height); });
				return true;
			}
			if (const int read = std::sscanf(a_arg.c_str(), "show,%f,%15[^,],%15s", &distance, mode, bulb);
				read >= 2 && distance > 0.0f && known() && (read == 2 || std::string_view(bulb) == "tested")) {
				AddTask([distance, swf = std::string_view(mode) == "swf", tested = read == 3] { Show(distance, swf, tested); });
				return true;
			}
			if (std::sscanf(a_arg.c_str(), "hide,%15s", mode) == 1 && known()) {
				AddTask([swf = std::string_view(mode) == "swf"] { Hide(swf); });
				return true;
			}
			if (a_arg == "describe") {
				AddTask([] {
					for (const auto& entry : g_shown)
						Describe(*entry.reference);
				});
				return true;
			}
			a_error = fmt::format("'{}' is not place,<distance>,<height>, show,<radius>,<plain|swf>[,tested], hide,<plain|swf> or describe", a_arg);
			return false;
		}
	}

	void RegisterCkMarkersCommand()
	{
		RegisterCommand("ck-markers", StartMarkers);
	}
}

#endif
