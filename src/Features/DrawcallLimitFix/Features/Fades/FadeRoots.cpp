// Fade roots on the scene lane. A fade root is an engine fade node shared by one or more object slots.
// The coordinator component lists one row per root, holds a reference to its node, and updates the row on engine events.

#include "Features/DrawcallLimitFix/Features/Fades/FadeRoots.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeScene.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeWriters.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadesInternal.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Observe/SoleHolds.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"  // NoteFadeRootUnmirrored
#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/Model/SceneMirror.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Shading/LightingConstants.h"

#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

namespace SceneRenderer::Scene
{
	namespace
	{
		/** @brief Member slots per root. Removal swaps with the last entry. */
		struct RootMembers
		{
			std::vector<std::vector<std::uint32_t>> lists;
			std::vector<std::uint32_t> position;
			void Add(std::uint32_t a_key, std::uint32_t a_slot)
			{
				if (lists.size() <= a_key)
					lists.resize(std::size_t(a_key) + 1);
				if (position.size() <= a_slot)
					position.resize(std::size_t(a_slot) + 1, ~0u);
				position[a_slot] = static_cast<std::uint32_t>(lists[a_key].size());
				lists[a_key].push_back(a_slot);
			}
			void Remove(std::uint32_t a_key, std::uint32_t a_slot)
			{
				auto& list = lists[a_key];
				const std::uint32_t at = position[a_slot];
				const std::uint32_t moved = list.back();
				list[at] = moved;
				position[moved] = at;
				list.pop_back();
				position[a_slot] = ~0u;
			}
			std::uint32_t First(std::uint32_t a_key) const { return a_key < lists.size() && !lists[a_key].empty() ? lists[a_key].front() : ~0u; }
			void Clear()
			{
				lists.clear();
				position.clear();
			}
			/** @brief Remove's precondition. */
			bool Has(std::uint32_t a_key, std::uint32_t a_slot) const
			{
				return a_key < lists.size() && a_slot < position.size() && position[a_slot] < lists[a_key].size() && lists[a_key][position[a_slot]] == a_slot;
			}
		};

		struct FadeRootState
		{
			RootMembers members;
			// The owned roots' nodes, as EntryOwnership posted them.
			ankerl::unordered_dense::set<const void*> owned;
			// Node references by root slot. Retirement keeps them alive while a published version still names the root.
			std::vector<RE::NiPointer<RE::NiAVObject>> owners;
			// Each tree root's key in fadeRootSwitch, by root slot.
			std::vector<const void*> treeSwitch;
		};

		// Made once and held for the session.
		FadeRootState* liveState = nullptr;

		template <class T>
		bool SameRows(const std::vector<T>& a_left, const std::vector<T>& a_right)
		{
			static_assert(std::is_trivially_copyable_v<T>);
			return a_left.size() == a_right.size() && (a_left.empty() || std::memcmp(a_left.data(), a_right.data(), a_left.size() * sizeof(T)) == 0);
		}

		bool SameIndex(const ankerl::unordered_dense::map<const void*, std::uint32_t>& a_left, const ankerl::unordered_dense::map<const void*, std::uint32_t>& a_right)
		{
			if (a_left.size() != a_right.size())
				return false;
			for (const auto& [key, value] : a_left)
				if (const auto it = a_right.find(key); it == a_right.end() || !(it->second == value))
					return false;
			return true;
		}

		struct LiveRoots
		{
			Extensions::TableFamilyColumns& family;
			FadeRootTables& roots;
		};
		LiveRoots LiveRootsOf(const Api::CoordinatorComponentContext& a_context)
		{
			auto& family = a_context.tables.families.Mutable(FadeRootFamilyId());
			return { family, *static_cast<FadeRootTables*>(family.columns.get()) };
		}

		std::shared_ptr<void> MakeComponent()
		{
			auto state = std::make_shared<FadeRootState>();
			liveState = state.get();
			return state;
		}

		FadeRootStatic FadeRootFromMirror(const Api::CoordinatorComponentContext& a_context, const void* a_node)
		{
			// Builds use these values until the seed arrives. The plan bits are a guess that the seed corrects.
			FadeRootStatic row;
			const auto& mirror = a_context.Mirror();
			const auto* node = mirror.Node(a_node);
			if (!node) {
				// The mirror lags by a frame, or the node is outside the world. The seed will bring the real values.
				NoteFadeRootUnmirrored();
				return row;
			}
			row.initial.currentFade = node->currentFade;
			row.initial.flags = node->fadeFlags;
			row.initial.levels = node->fadeLevel | (std::uint32_t(node->fadeType) << 8);
			row.fadeAmount = node->fadeAmount;
			row.nearDistance = node->fadeNear;
			row.farDistance = node->fadeFar;
			row.bits = (std::uint32_t(node->fade109) << kFadeRootBitsShift) |
			           ((node->kind & SceneCapture::kKindTree) ? (kFadeRootTree | kFadeRootTreeThresholds) : kFadeRootFade);
			if (node->treeLodSwitch)
				if (const auto* lodSwitch = mirror.Node(node->treeLodSwitch); lodSwitch && lodSwitch->switchIndex > 0)
					row.bits |= kFadeRootTreeLod;
			return row;
		}

		/** @brief Starts a new generation for the row and asks for a fresh seed into the other seed row. */
		void RequestFadeSeed(const Api::CoordinatorComponentContext& a_context, FadeRootTables& a_roots, std::uint32_t a_root, FadeRootStatic& a_row)
		{
			const auto& owners = a_context.State<FadeRootState>().owners;
			a_row.bits ^= kFadeRootSeedOdd;
			a_row.generation = ++a_roots.fadeRootGenerations;
			if (a_root < owners.size() && owners[a_root])
				a_context.RequestSeed({ owners[a_root], a_root, a_row.generation, static_cast<std::uint32_t>(FadeSeedRow(a_root, a_row.bits)) });
		}

		void ForgetTreeSwitch(FadeRootState& a_state, FadeRootTables& a_roots, std::uint32_t a_root)
		{
			if (a_root >= a_state.treeSwitch.size())
				return;
			// Another root may have taken the switch since.
			const auto it = a_roots.fadeRootSwitch.find(std::exchange(a_state.treeSwitch[a_root], nullptr));
			if (it != a_roots.fadeRootSwitch.end() && it->second == a_root)
				a_roots.fadeRootSwitch.erase(it);
		}

		/** @brief Removes a slot from its root. The last member leaving retires the root. */
		void UnlistFadeRoot(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_slot)
		{
			auto [family, roots] = LiveRootsOf(a_context);
			if (a_slot >= family.objectRow.size() || family.objectRow[a_slot] == kNoFadeRoot)
				return;
			family.NoteWrite();
			auto& state = a_context.State<FadeRootState>();
			auto& members = state.members;
			auto& current = family.objectRow[a_slot];
			if (members.Has(current, a_slot))
				members.Remove(current, a_slot);
			// The row names one of its members, so pick another if this slot was it.
			if (current < roots.fadeRoots.size() && roots.fadeRoots[current].object == a_slot && roots.fadeRootRefs[current] > 1) {
				roots.fadeRoots[current].object = members.First(current);
				family.Mark(current);
			}
			if (current < roots.fadeRootRefs.size() && --roots.fadeRootRefs[current] == 0) {
				const auto* node = static_cast<const RE::NiAVObject*>(roots.fadeRootNode[current]);
				ForgetTreeSwitch(state, roots, current);
				roots.fadeRootIndex.erase(node);
				roots.fadeRootNode[current] = nullptr;
				if (current < state.owners.size())
					a_context.HandBack(std::move(state.owners[current]));
				roots.fadeRoots[current] = FadeRootStatic{};
				a_context.tables.Retire(SceneTables::kRetiredFamilyRow, current, FadeRootFamilyId().index);
				family.Mark(current);
			}
			current = kNoFadeRoot;
		}

		/** @brief Has changes of a tree's LOD switch refresh its root's row. The mirror can get the node's record after the listing. */
		void FollowTreeSwitch(const Api::CoordinatorComponentContext& a_context, const LiveRoots& a_live, const void* a_node, std::uint32_t a_root)
		{
			const auto* record = a_context.Mirror().Node(a_node);
			if (!record || !record->treeLodSwitch)
				return;
			auto& switches = a_live.roots.fadeRootSwitch;
			if (const auto it = switches.find(record->treeLodSwitch); it != switches.end() && it->second == a_root)
				return;
			a_live.family.NoteWrite();
			auto& state = a_context.State<FadeRootState>();
			ForgetTreeSwitch(state, a_live.roots, a_root);
			if (state.treeSwitch.size() <= a_root)
				state.treeSwitch.resize(std::size_t(a_root) + 1);
			state.treeSwitch[a_root] = record->treeLodSwitch;
			switches.insert_or_assign(record->treeLodSwitch, a_root);
		}

		/** @brief Marks a root by its member's kObjectMapHidden. All its members are below the same node, so any of them has it right. */
		void MarkMapHidden(const Api::CoordinatorComponentContext& a_context, const LiveRoots& a_live, std::uint32_t a_root, std::uint32_t a_slot)
		{
			const auto& flags = a_context.tables.sceneFlags;
			const bool hidden = a_slot < flags.size() && (flags[a_slot] & kObjectMapHidden);
			auto& row = a_live.roots.fadeRoots[a_root];
			const std::uint32_t bits = (row.bits & ~kFadeRootMapHidden) | (hidden ? kFadeRootMapHidden : 0u);
			if (bits == row.bits)
				return;
			row.bits = bits;
			a_live.family.Mark(a_root);
		}

		std::uint32_t ListNewRoot(const Api::CoordinatorComponentContext& a_context, const LiveRoots& a_live, const void* a_node, std::uint32_t a_slot,
			RE::NiPointer<RE::NiAVObject>&& a_owner)
		{
			auto& [family, roots] = a_live;
			auto& state = a_context.State<FadeRootState>();
			std::uint32_t r;
			if (!roots.fadeRootFree.empty()) {
				r = roots.fadeRootFree.back();
				roots.fadeRootFree.pop_back();
			} else {
				r = static_cast<std::uint32_t>(roots.fadeRoots.size());
				roots.fadeRoots.emplace_back();
				roots.fadeRootRefs.push_back(0);
				roots.fadeRootNode.push_back(nullptr);
			}
			// Scene work reads no engine memory. The node's real values come from the seed in the frame that first draws this generation.
			auto row = FadeRootFromMirror(a_context, a_node);
			row.object = a_slot;
			row.bits |= roots.fadeRoots[r].bits & kFadeRootSeedOdd;
			if (state.owned.contains(a_node))
				row.bits |= kFadeRootEntryOwned;
			roots.fadeRootNode[r] = a_node;
			if (state.owners.size() <= r)
				state.owners.resize(std::size_t(r) + 1);
			state.owners[r] = std::move(a_owner);
			RequestFadeSeed(a_context, roots, r, row);
			roots.fadeRoots[r] = row;
			FollowTreeSwitch(a_context, a_live, a_node, r);
			family.Mark(r);
			return r;
		}

		/** @brief Lists the fade node a written slot names, or unlists the slot if it names none. */
		void ListFadeRoot(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_slot)
		{
			const auto* geometry = a_context.ObjectGeometry(a_slot);
			const auto* property = geometry ? a_context.Mirror().Leaf(geometry).property : nullptr;
			const auto* node = property ? static_cast<const RE::NiAVObject*>(property->fadeNode) : nullptr;
			// The engine's shared empty fade node sits outside the scene graph and serves thousands of geometries.
			// Treating it as a root would make FadeStateCS and the write-back write a static engine node.
			if (node == Engine::EmptyFadeNode())
				node = nullptr;
			const auto live = LiveRootsOf(a_context);
			auto& [family, roots] = live;
			// A new root is held through the entry's pinned reference, never the raw key. No reference means no root.
			RE::NiPointer<RE::NiAVObject> owner;
			if (node && !roots.fadeRootIndex.contains(node) && !(owner = a_context.HoldFadeNode(a_slot, node)))
				node = nullptr;
			if (family.objectRow.size() <= a_slot) {
				family.NoteWrite();
				family.objectRow.resize(std::size_t(a_slot) + 1, kNoFadeRoot);
			}
			if (const std::uint32_t current = family.objectRow[a_slot]; node && current < roots.fadeRootNode.size() && roots.fadeRootNode[current] == node) {
				MarkMapHidden(a_context, live, current, a_slot);
				return;
			}
			if (!node && family.objectRow[a_slot] == kNoFadeRoot)
				return;
			family.NoteWrite();
			UnlistFadeRoot(a_context, a_slot);
			// The slot's root changes here, to another root or to none. The main and shadow inputs keep the root's row, so they are
			// taken again; the table diff has no fade root column.
			a_context.tables.NoteChange(a_slot, kChangeBindings);
			if (!node)
				return;
			auto [it, inserted] = roots.fadeRootIndex.try_emplace(node, 0u);
			if (inserted)
				it->second = ListNewRoot(a_context, live, node, a_slot, std::move(owner));
			++roots.fadeRootRefs[it->second];
			a_context.State<FadeRootState>().members.Add(it->second, a_slot);
			family.objectRow[a_slot] = it->second;
			MarkMapHidden(a_context, live, it->second, a_slot);
		}

		void MarkFadeRootOwned(const LiveRoots& a_live, const void* a_node, bool a_owned)
		{
			auto& [family, roots] = a_live;
			const auto it = roots.fadeRootIndex.find(a_node);
			if (it == roots.fadeRootIndex.end())
				return;
			auto& row = roots.fadeRoots[it->second];
			row.bits = (row.bits & ~kFadeRootEntryOwned) | (a_owned ? kFadeRootEntryOwned : 0u);
			family.Mark(it->second);
		}

		/** @brief Takes the full set of owned roots and updates the rows that changed. */
		void ApplyAdmitted(const Api::CoordinatorComponentContext& a_context, std::span<const void* const> a_roots)
		{
			const auto live = LiveRootsOf(a_context);
			auto& state = a_context.State<FadeRootState>();
			ankerl::unordered_dense::set<const void*> owned(a_roots.begin(), a_roots.end());
			for (const auto* node : state.owned)
				if (!owned.contains(node))
					MarkFadeRootOwned(live, node, false);
			for (const auto* node : owned)
				if (!state.owned.contains(node))
					MarkFadeRootOwned(live, node, true);
			state.owned = std::move(owned);
		}

		/** @brief A placement snap. Rebuilds the row in a new generation, so the GPU state restarts from the node. */
		void ReseedFadeRoot(const Api::CoordinatorComponentContext& a_context, const void* a_node)
		{
			const auto live = LiveRootsOf(a_context);
			auto& [family, roots] = live;
			const auto it = roots.fadeRootIndex.find(a_node);
			if (it == roots.fadeRootIndex.end())
				return;
			FollowTreeSwitch(a_context, live, a_node, it->second);
			auto& row = roots.fadeRoots[it->second];
			const std::uint32_t object = row.object;
			const std::uint32_t kept = row.bits & (kFadeRootMapHidden | kFadeRootEntryOwned | kFadeRootSeedOdd);
			row = FadeRootFromMirror(a_context, a_node);
			row.object = object;
			row.bits |= kept;
			RequestFadeSeed(a_context, roots, it->second, row);
			family.Mark(it->second);
		}

		/** @brief The node's fadeAmount or LOD type was stored. Updates the row's inputs and keeps the GPU state. */
		void RefreshFadeInputs(const Api::CoordinatorComponentContext& a_context, const void* a_node)
		{
			auto [family, roots] = LiveRootsOf(a_context);
			const auto it = roots.fadeRootIndex.find(a_node);
			if (it == roots.fadeRootIndex.end())
				return;
			auto& row = roots.fadeRoots[it->second];
			// The mirror already has the new value, applied before this batch's structural events.
			const auto* record = a_context.Mirror().Node(a_node);
			if (!record)
				return;
			const float amount = record->fadeAmount;
			const std::uint32_t bits = (row.bits & ~kFadeRootTypeMask) | kFadeRootTyped | (std::uint32_t(record->fadeType) << kFadeRootTypeShift);
			if (bits == row.bits && std::memcmp(&amount, &row.fadeAmount, sizeof(amount)) == 0)
				return;
			// Inputs, not state. FadeStateCS steps amountFade toward the amount as the engine does, and a new type starts its fade from
			// the current one.
			row.fadeAmount = amount;
			row.bits = bits;
			family.Mark(it->second);
		}

		void ApplyFadeKeys(const Api::CoordinatorComponentContext& a_context, Api::EngineChannelId a_channel, std::span<const void* const> a_keys)
		{
			if (a_channel == FadeSnapsChannelId()) {
				for (const void* node : a_keys)
					ReseedFadeRoot(a_context, node);
			} else if (a_channel == FadeAmountsChannelId()) {
				for (const void* node : a_keys)
					RefreshFadeInputs(a_context, node);
			}
		}

		/** @brief A tree root's LOD switch changed. */
		void RefreshFadeRootSwitch(const Api::CoordinatorComponentContext& a_context, const void* a_switch)
		{
			auto [family, roots] = LiveRootsOf(a_context);
			const auto it = roots.fadeRootSwitch.find(a_switch);
			if (it == roots.fadeRootSwitch.end() || it->second >= roots.fadeRoots.size() || !roots.fadeRootNode[it->second])
				return;
			auto& row = roots.fadeRoots[it->second];
			const auto* lodSwitch = a_context.Mirror().Node(a_switch);
			const bool selected = lodSwitch && lodSwitch->switchIndex > 0;
			if (selected == ((row.bits & kFadeRootTreeLod) != 0))
				return;
			// An input, not state. No new generation, so the GPU state row is kept.
			row.bits = selected ? (row.bits | kFadeRootTreeLod) : (row.bits & ~kFadeRootTreeLod);
			family.Mark(it->second);
		}

		// Node references go back through the retirement chain. Fades registers last so this runs after every other component's reset.
		void Reset(const Api::CoordinatorComponentContext& a_context)
		{
			auto& state = a_context.State<FadeRootState>();
			a_context.HandBack(state.owners);
			state.members.Clear();
			state.treeSwitch.clear();
		}
	}

	namespace
	{
		// Install; read-only after.
		Api::TableFamilyId fadeRootFamily;
		Api::CoordinatorComponentId fadeRootComponent;

		// The root reference is stored as root + 1 in bits 9-31 of recordFlags. Core's bits stay below.
		constexpr std::uint32_t kFadeRootRecordWord = static_cast<std::uint32_t>(offsetof(BindlessObject, recordFlags) / 4);
		static_assert(kRecordFadeRootShift == 9, "the fade roots' record reference is bits 9-31 of recordFlags");
	}

	Api::TableFamilyId FadeRootFamilyId()
	{
		return fadeRootFamily;
	}

	Api::CoordinatorComponentId FadeRootComponentId()
	{
		return fadeRootComponent;
	}

	std::shared_ptr<void> MakeFadeRoots()
	{
		return std::make_shared<FadeRootTables>();
	}

	void AssignFadeRoots(void* a_to, const void* a_from)
	{
		*static_cast<FadeRootTables*>(a_to) = *static_cast<const FadeRootTables*>(a_from);
	}

	void AssignFadeRootRow(void* a_to, const void* a_from, std::uint32_t a_row)
	{
		// Only the row column is copied per row. The other columns change under NoteWrite, which copies the whole family.
		auto& to = *static_cast<FadeRootTables*>(a_to);
		const auto& from = *static_cast<const FadeRootTables*>(a_from);
		if (a_row < to.fadeRoots.size() && a_row < from.fadeRoots.size())
			to.fadeRoots[a_row] = from.fadeRoots[a_row];
		to.fadeRootGenerations = from.fadeRootGenerations;
	}

	bool SameFadeRoots(const void* a_left, const void* a_right)
	{
		const auto& x = *static_cast<const FadeRootTables*>(a_left);
		const auto& y = *static_cast<const FadeRootTables*>(a_right);
		return SameRows(x.fadeRoots, y.fadeRoots) && SameRows(x.fadeRootRefs, y.fadeRootRefs) && SameRows(x.fadeRootFree, y.fadeRootFree) &&
		       SameRows(x.fadeRootNode, y.fadeRootNode) && SameIndex(x.fadeRootIndex, y.fadeRootIndex) && SameIndex(x.fadeRootSwitch, y.fadeRootSwitch);
	}

	void ClearFadeRoots(void* a_columns)
	{
		// Generations keep counting, because seeds are told apart by generation.
		auto& roots = *static_cast<FadeRootTables*>(a_columns);
		roots.fadeRoots.clear();
		roots.fadeRootRefs.clear();
		roots.fadeRootFree.clear();
		roots.fadeRootNode.clear();
		roots.fadeRootIndex.clear();
		roots.fadeRootSwitch.clear();
	}

	void RecycleFadeRoot(void* a_columns, std::uint32_t a_row)
	{
		static_cast<FadeRootTables*>(a_columns)->fadeRootFree.push_back(a_row);
	}

	std::uint32_t FadeRootRows(const void* a_columns)
	{
		return static_cast<std::uint32_t>(static_cast<const FadeRootTables*>(a_columns)->fadeRoots.size());
	}

	void ViewFadeRoots(const void* a_columns, Api::RootListView& a_out)
	{
		const auto& roots = *static_cast<const FadeRootTables*>(a_columns);
		a_out.rows = roots.fadeRoots;
		a_out.nodes = roots.fadeRootNode;
		a_out.index = &roots.fadeRootIndex;
	}

	Api::CoordinatorComponent FadeRootComponent()
	{
		return { .name = "fade roots",
			.make = &MakeComponent,
			.slots = { .written = &ListFadeRoot, .released = &UnlistFadeRoot },
			.retirement = { .reset = &Reset },
			.events = { .keys = &ApplyFadeKeys, .switched = &RefreshFadeRootSwitch, .admitted = &ApplyAdmitted } };
	}

	void OwnerLines(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
	{
		// Nodes that only these owners keep alive.
		DCLF::Diagnostics::SoleHolds owners;
		for (const auto& owner : a_context.State<FadeRootState>().owners)
			owners.Add(owner.get());
		const auto& roots = LiveRootsOf(a_context).roots;
		a_text += fmt::format("[DCLF] fade roots: {}; {} listed by node, {} rows ({} free)", owners.Text("owners"), roots.fadeRootIndex.size(), roots.fadeRoots.size(),
			roots.fadeRootFree.size());
	}

	std::size_t OwnedFadeRoots()
	{
		return liveState ? liveState->owned.size() : 0;
	}

	void FadeRootsGrowth(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
	{
		const auto& state = a_context.State<FadeRootState>();
		const auto list = Extensions::RootListOf(a_context.tables);
		std::size_t owners = 0;
		for (const auto& owner : state.owners)
			owners += owner ? 1u : 0u;
		std::size_t memberLists = 0;
		for (const auto& members : state.members.lists)
			memberLists += members.empty() ? 0u : 1u;
		a_text += fmt::format("fade roots rows {}\n", list.rows.size());
		a_text += fmt::format("fade roots listed {}\n", list.index ? list.index->size() : 0u);
		a_text += fmt::format("fade roots owned {}\n", state.owned.size());
		a_text += fmt::format("fade roots owners {} (slots {})\n", owners, state.owners.size());
		a_text += fmt::format("fade roots member lists {} (capacity {})\n", memberLists, state.members.lists.size());
	}
}

namespace DCLF::Features::Fades
{
	void RegisterScene(Api::InstallContext& a_context)
	{
		// The record reference has 23 bits. No tag is needed because each row carries its generation.
		Scene::fadeRootFamily = a_context.RegisterTableFamily({ .name = "fade roots",
			.make = &Scene::MakeFadeRoots,
			.assign = &Scene::AssignFadeRoots,
			.assignRow = &Scene::AssignFadeRootRow,
			.same = &Scene::SameFadeRoots,
			.clear = &Scene::ClearFadeRoots,
			.recycle = &Scene::RecycleFadeRoot,
			.recordWord = Scene::kFadeRootRecordWord,
			.recordShift = kRecordFadeRootShift,
			.recordBias = 1,
			.recordTag = false,
			.journaled = true,
			.rows = &Scene::FadeRootRows });
		// Must be the last component, so its reset hands owners back after every other reset.
		Scene::fadeRootComponent = a_context.RegisterCoordinatorComponent(Scene::FadeRootComponent());
		a_context.RegisterReportLines({ .name = "fade root owners", .point = Api::ReportPoint::SceneCoordinatorLastPass, .component = Scene::fadeRootComponent, .componentText = &Scene::OwnerLines });
		a_context.RegisterReportLines({ .name = "fade roots", .point = Api::ReportPoint::CaptureGrowth, .component = Scene::fadeRootComponent, .componentText = &Scene::FadeRootsGrowth });
	}
}
