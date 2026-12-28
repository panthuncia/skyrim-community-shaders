// The test runner's "direct-update" command: moves bones of a still reference with plain stores and calls their parent's UpdateDownwardPass
// itself, as a plugin may (Dynamic Bloodpool Framework does), then compares the palette that the lane publishes with the bones. Our DLL is
// outside the game's code, so SceneWriterFramework sees the call as a plugin's.
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#	include "SceneRenderer/EngineAccess/Lifetime.h"
#	include "SceneRenderer/EngineAccess/LiveReads.h"
#	include "SceneRenderer/Gpu/ScenePublish.h"
#	include "SceneRenderer/Gpu/WriterPublish.h"
#	include "Snapshot/Holders.h"

#	include <charconv>

namespace Testing
{
	namespace
	{
		namespace ScenePublish = SceneRenderer::ScenePublish;
		using Rows = std::vector<std::array<float, 4>>;

		constexpr float kRadius = 4000.0f;
		constexpr float kLift = 25.0f;        // game units up in the parent's space
		constexpr std::uint32_t kTables = 3;  // published tables that must agree before a phase ends
		constexpr std::size_t kMostCandidates = 32;

		struct Bone
		{
			RE::NiPointer<RE::NiAVObject> node;  // holder: Testing.DirectUpdate
			RE::NiPoint3 rest;                   // its local place before the test
		};
		struct Candidate
		{
			RE::NiPointer<RE::TESObjectREFR> reference;  // holder: Testing.DirectUpdate
			RE::NiPointer<RE::BSGeometry> geometry;      // holder: Testing.DirectUpdate
			RE::NiPointer<RE::NiNode> parent;            // holder: Testing.DirectUpdate
			std::vector<Bone> bones;                     // parent's children among the skin's bones
			float distance = 0.0f;
		};
		enum class Phase : std::uint8_t
		{
			Idle,
			Settled,  // the published palette must be the bones' own
			Control,  // the bones are moved by plain stores: nothing may update or publish them
			Called    // the parent's slot was called: the published palette must be the moved bones'
		};

		// The main thread's.
		struct Trial
		{
			Phase phase = Phase::Idle;
			Candidate on;
			std::vector<Candidate> left;  // the next one last
			Rows before, after;
			std::uint32_t tables = 0;  // that agreed in this phase
			std::uint64_t serial = 0;  // of the awaited table: a late one belongs to no phase
			bool awaiting = false;
			bool moved = false;
			std::uint32_t passedOver = 0;
		};
		Trial g_trial;

		namespace H = ::Snapshot::Holders;
		[[maybe_unused]] const bool g_trialHolders = H::Register({ .name = "Testing.DirectUpdate",
			.bound = H::Bound::World,
			.side = H::Side::Game,
			.count = [] { return H::Count{ .items = g_trial.left.size() + (g_trial.on.geometry ? 1 : 0) }; },
			.holds = "a reference whose bones the test command moves, or may",
			.end = [] {
				// With no signal: a step that waits for one runs into its timeout. The bones go with the world.
				if (g_trial.phase != Phase::Idle)
					logger::error("[TEST] direct-update: FAIL: the world ended first");
				const auto serial = g_trial.serial + 1;
				g_trial = {};
				g_trial.serial = serial; } });

		Rows RowsNow(const RE::BSGeometry& a_geometry)
		{
			const SceneRenderer::Engine::LiveReads::HookScope reads;
			Rows rows;
			(void)SceneRenderer::WriterPublish::SamplePaletteRows(a_geometry, rows);
			return rows;
		}

		bool SameRows(const Rows& a_left, const Rows& a_right)
		{
			return a_left.size() == a_right.size() && !std::memcmp(a_left.data(), a_right.data(), a_left.size() * sizeof(Rows::value_type));
		}

		void CallDownwardPass(const Candidate& a_on)
		{
			RE::NiUpdateData data{};
			a_on.parent->UpdateDownwardPass(data, 0);
		}

		void PutBack()
		{
			if (!std::exchange(g_trial.moved, false))
				return;
			for (const auto& bone : g_trial.on.bones)
				bone.node->local.translate = bone.rest;
			CallDownwardPass(g_trial.on);
		}

		std::string Name(const Candidate& a_on)
		{
			return fmt::format("'{}' of {:08X}, {} bones under '{}'", a_on.geometry->name.c_str(), a_on.reference->GetFormID(), a_on.bones.size(), a_on.parent->name.c_str());
		}

		void Finish(bool a_passed, const std::string& a_text)
		{
			if (a_passed)
				logger::info("[TEST] direct-update: PASS: {}", a_text);
			else
				logger::error("[TEST] direct-update: FAIL: {}", a_text);
			g_trial.phase = Phase::Idle;
			g_trial.left.clear();
			GiveSignal("direct-update");
		}

		void Enter(Phase a_phase)
		{
			g_trial.phase = a_phase;
			g_trial.tables = 0;
			// A table that is still on its way was cut before what this phase starts with.
			++g_trial.serial;
			g_trial.awaiting = false;
		}

		void NextCandidate()
		{
			PutBack();
			g_trial.on = {};
			if (g_trial.left.empty()) {
				Finish(false, fmt::format("no still reference with a drawn skin near the player ({} passed over)", g_trial.passedOver));
				return;
			}
			g_trial.on = std::move(g_trial.left.back());
			g_trial.left.pop_back();
			Enter(Phase::Settled);
		}

		void PassOver(const char* a_why)
		{
			++g_trial.passedOver;
			logger::info("[TEST] direct-update: passed over {}: {}", Name(g_trial.on), a_why);
			NextCandidate();
		}

		/** @brief The main thread, with the palette of the awaited cut's table. a_known: the table has the shape's placement. */
		void Judge(std::uint64_t a_serial, bool a_known, const Rows& a_published)
		{
			auto& t = g_trial;
			if (t.phase == Phase::Idle || a_serial != t.serial)
				return;
			t.awaiting = false;
			const auto& geometry = *t.on.geometry;
			const auto* root = t.on.reference->Get3D();
			if (!root || !SceneRenderer::SceneCapture::InWorld(&geometry) || !SceneRenderer::Engine::Lifetime::SkinBonesReadable(geometry, *t.on.reference)) {
				// Its bones may be gone: they stay as they are.
				t.moved = false;
				PassOver("it left the world");
				return;
			}
			const Rows now = RowsNow(geometry);
			switch (t.phase) {
			case Phase::Settled:
				if (!a_known || now.empty() || !SameRows(a_published, now)) {
					PassOver("its published palette is not its bones' before the test");
					return;
				}
				if (++t.tables < kTables)
					return;
				t.before = now;
				t.moved = true;
				for (const auto& bone : t.on.bones)
					bone.node->local.translate.z = bone.rest.z + kLift;
				Enter(Phase::Control);
				return;
			case Phase::Control:
				if (!SameRows(now, t.before) || !SameRows(a_published, t.before)) {
					PassOver("something else updates it");
					return;
				}
				if (++t.tables < kTables)
					return;
				CallDownwardPass(t.on);
				t.after = RowsNow(geometry);
				if (SameRows(t.after, t.before)) {
					PassOver("the call did not move its palette");
					return;
				}
				Enter(Phase::Called);
				return;
			case Phase::Called:
				if (!SameRows(now, t.after)) {
					PassOver("something else moved its bones after the call");
					return;
				}
				// The first table cut after the call has all that was written before it, so one that differs is a missed write.
				if (!a_known || !SameRows(a_published, now)) {
					Finish(false, fmt::format("{}: after the call the published palette is {}", Name(t.on),
									  !a_known                        ? "missing" :
									  SameRows(a_published, t.before) ? "still the old one" :
																		"neither the old one nor the bones'"));
					return;
				}
				if (++t.tables == kTables)
					Finish(true, fmt::format("{}: {} published tables have the palette of the bones that the call moved", Name(t.on), kTables));
				return;
			default:
				return;
			}
		}

		/** @brief The main thread, at each cut: asks its table for the shape's palette. */
		void FollowCut(const ScenePublish::Promised<ScenePublish::SceneTable>& a_table)
		{
			auto& t = g_trial;
			if (t.phase == Phase::Idle || std::exchange(t.awaiting, true))
				return;
			// On the lane the shape is a key only.
			a_table.WhenMade([key = static_cast<const void*>(t.on.geometry.get()), serial = ++t.serial](const std::shared_ptr<const ScenePublish::SceneTable>& a_made) {
				const ScenePublish::Placement* placement = nullptr;
				if (a_made)
					(void)a_made->PlacementOf(key, placement);
				const bool known = placement && placement->palette;
				AddTask([serial, known, palette = known ? placement->palette : std::make_shared<const Rows>()] { Judge(serial, known, *palette); });
			});
		}

		/** @brief The parent of most of a_geometry's bones, below a_root where there is one, with those bones. */
		bool ChooseBones(const RE::NiAVObject& a_root, const RE::BSGeometry& a_geometry, Candidate& a_out)
		{
			const auto* skin = a_geometry.GetGeometryRuntimeData().skinInstance.get();
			const auto* data = skin ? skin->skinData.get() : nullptr;
			if (!data || !skin->bones)
				return false;
			std::vector<std::pair<RE::NiNode*, std::vector<RE::NiAVObject*>>> parents;
			for (std::uint32_t i = 0; i < data->GetBoneCount(); ++i) {
				auto* bone = skin->bones[i];
				auto* parent = bone ? bone->parent : nullptr;
				if (!parent)
					continue;
				auto it = std::ranges::find(parents, parent, [](const auto& a_entry) { return a_entry.first; });
				if (it == parents.end()) {
					parents.emplace_back(parent, std::vector<RE::NiAVObject*>{});
					it = std::prev(parents.end());
				}
				if (!std::ranges::contains(it->second, bone))
					it->second.push_back(bone);
			}
			const auto rank = [&](const auto& a_entry) { return std::pair{ a_entry.first != &a_root, a_entry.second.size() }; };
			const auto best = std::ranges::max_element(parents, {}, rank);
			if (best == parents.end())
				return false;
			a_out.parent.reset(best->first);
			for (auto* bone : best->second)
				a_out.bones.push_back({ RE::NiPointer<RE::NiAVObject>(bone), bone->local.translate });
			return true;
		}

		void AddReference(RE::TESObjectREFR* a_reference, const RE::NiPoint3& a_from)
		{
			auto* root = a_reference && !a_reference->As<RE::Actor>() ? a_reference->Get3D() : nullptr;
			if (!root || root->GetAppCulled())
				return;
			RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
				Candidate candidate;
				if (!a_geometry->GetGeometryRuntimeData().skinInstance || a_geometry->GetAppCulled() || !SceneRenderer::SceneCapture::InWorld(a_geometry) ||
					!SceneRenderer::Engine::Lifetime::SkinBonesReadable(*a_geometry, *a_reference) || !ChooseBones(*root, *a_geometry, candidate))
					return RE::BSVisit::BSVisitControl::kContinue;
				candidate.reference.reset(a_reference);
				candidate.geometry.reset(a_geometry);
				candidate.distance = a_reference->GetPosition().GetDistance(a_from);
				g_trial.left.push_back(std::move(candidate));
				return RE::BSVisit::BSVisitControl::kStop;
			});
		}

		/** @brief a_form's reference, or for 0 those near the player. */
		void Begin(RE::FormID a_form)
		{
			if (g_trial.phase != Phase::Idle) {
				logger::error("[TEST] direct-update: the last one is still running");
				return;
			}
			PutBack();
			g_trial.on = {};
			g_trial.left.clear();
			g_trial.passedOver = 0;
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: a main thread task of the test runner
			auto* tes = RE::TES::GetSingleton();                 // engine-read: a main thread task of the test runner
			if (a_form)
				AddReference(RE::TESForm::LookupByID<RE::TESObjectREFR>(a_form), {});
			else if (player && tes)
				tes->ForEachReferenceInRange(player, kRadius, [&](RE::TESObjectREFR* a_reference) {
					AddReference(a_reference, player->GetPosition());
					return RE::BSContainer::ForEachResult::kContinue;
				});
			std::ranges::sort(g_trial.left, std::greater{}, &Candidate::distance);
			if (g_trial.left.size() > kMostCandidates)
				g_trial.left.erase(g_trial.left.begin(), g_trial.left.end() - kMostCandidates);
			NextCandidate();
		}

		void Restore()
		{
			const bool moved = g_trial.moved;
			const std::string name = moved ? Name(g_trial.on) : std::string{};
			if (g_trial.phase != Phase::Idle)
				Finish(false, "restored before it was done");
			PutBack();
			g_trial.on = {};
			logger::info("[TEST] direct-update: {}{}", moved ? "restored " : "nothing to restore", name);
		}

		/** @brief near | <reference form id, hex> | restore */
		bool Start(const std::string& a_arg, std::string& a_error)
		{
			if (a_arg == "restore") {
				AddTask([] { Restore(); });
				return true;
			}
			RE::FormID form = 0;
			if (!a_arg.empty() && a_arg != "near") {
				std::string_view text = a_arg;
				if (text.starts_with("0x"))
					text.remove_prefix(2);
				const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), form, 16);
				if (error != std::errc{} || end != text.data() + text.size() || !form) {
					a_error = fmt::format("'{}' is not near, a reference's form id in hex, or restore", a_arg);
					return false;
				}
			}
			AddTask([form] { Begin(form); });
			return true;
		}
	}

	void InstallDirectUpdate()
	{
		ScenePublish::FollowCuts(&FollowCut);
	}

	void RegisterDirectUpdateCommand()
	{
		RegisterCommand("direct-update", Start);
	}
}

#endif
