// Tree slots for residents that draw under a tree node, with their owned nodes and seed requests.

#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWindTables.h"
#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWindScene.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Extensions/TableFamilies.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/Model/Tables.h"

#include <memory>
#include <utility>
#include <vector>

namespace DCLF::Features::TreeWind
{
	namespace
	{
		Api::TableFamilyId treeFamily;          // install
		Api::CoordinatorComponentId component;  // install

		struct TreeComponent
		{
			// By tree slot, owned while listed. A published version that names one keeps it through the retirement chain.
			std::vector<RE::NiPointer<RE::NiAVObject>> owners;
		};

		std::shared_ptr<void> MakeTrees() { return std::make_shared<TreeTables>(); }

		void AssignTrees(void* a_to, const void* a_from)
		{
			*static_cast<TreeTables*>(a_to) = *static_cast<const TreeTables*>(a_from);
		}

		void ClearTrees(void* a_columns)
		{
			auto& trees = *static_cast<TreeTables*>(a_columns);
			trees.trees.clear();
			trees.treeRefs.clear();
			trees.treeFree.clear();
			trees.treeNode.clear();
			trees.treeIndex.clear();
			++trees.treesContentEpoch;
		}

		void RecycleTree(void* a_columns, std::uint32_t a_row)
		{
			static_cast<TreeTables*>(a_columns)->treeFree.push_back(a_row);
		}

		// A revision's reuse witnesses these rows rather than every write of the family.
		std::uint32_t TreeRows(const void* a_columns)
		{
			return static_cast<std::uint32_t>(static_cast<const TreeTables*>(a_columns)->trees.size());
		}

		std::shared_ptr<void> MakeComponent() { return std::make_shared<TreeComponent>(); }

		/** @brief The tree's last member retires the slot. */
		void UnlistTree(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_slot)
		{
			auto& tables = a_context.tables;
			auto& family = tables.families.Mutable(treeFamily);
			if (a_slot >= family.objectRow.size())
				return;
			family.NoteWrite();
			auto& trees = *static_cast<TreeTables*>(family.columns.get());
			auto& owners = a_context.State<TreeComponent>().owners;
			auto& current = family.objectRow[a_slot];
			if (current < trees.treeRefs.size() && --trees.treeRefs[current] == 0) {
				trees.treeIndex.erase(trees.treeNode[current]);
				trees.treeNode[current] = nullptr;
				if (current < owners.size())
					a_context.HandBack(std::move(owners[current]));
				tables.Retire(LiveTables::kRetiredFamilyRow, current, treeFamily.index);
			}
			current = kNoTree;
		}

		/** @brief A tree slot for a tree member. Any other member gives its slot back. */
		void ListTree(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_slot)
		{
			auto& tables = a_context.tables;
			auto& family = tables.families.Mutable(treeFamily);
			auto& trees = *static_cast<TreeTables*>(family.columns.get());
			auto& owners = a_context.State<TreeComponent>().owners;
			const bool tree = a_slot < tables.objects.size() && (tables.objects[a_slot].flags & kObjectTreeAnim);
			const auto* geometry = a_slot < tables.objectGeometry.size() ? tables.objectGeometry[a_slot] : nullptr;
			// From the seed taken at frame start, since the scene work reads no engine memory.
			TreeStatic row;
			const void* node = nullptr;
			if (tree && geometry) {
				std::uint32_t kind = 0;
				if (const void* fadeNode = a_context.MirroredFadeNode(a_slot, kind); fadeNode && (kind & Api::kMirroredKindLeafAnim))
					node = fadeNode;
			}
			// Owned from the entry's pins, never from the key. Without one it stays nodeless.
			RE::NiPointer<RE::NiAVObject> owner;
			if (node && !trees.treeIndex.contains(node) && !(owner = a_context.HoldFadeNode(a_slot, node)))
				node = nullptr;
			if (family.objectRow.size() <= a_slot) {
				family.NoteWrite();
				family.objectRow.resize(std::size_t(a_slot) + 1, kNoTree);
			}
			auto& current = family.objectRow[a_slot];
			const std::uint32_t wanted = !tree ? kNoTree : !node ? kNodelessTree :
			                                                       kNoTree;
			if (node && current < trees.treeNode.size() && trees.treeNode[current] == node)
				return;
			if (!node && current == wanted)
				return;
			family.NoteWrite();
			UnlistTree(a_context, a_slot);
			if (!node) {
				current = wanted;
				return;
			}
			auto [it, inserted] = trees.treeIndex.try_emplace(node, 0u);
			if (inserted) {
				std::uint32_t t;
				if (!trees.treeFree.empty()) {
					t = trees.treeFree.back();
					trees.treeFree.pop_back();
				} else {
					t = static_cast<std::uint32_t>(trees.trees.size());
					trees.trees.emplace_back();
					trees.treeRefs.push_back(0);
					trees.treeNode.push_back(nullptr);
					family.rowTag.push_back(0);
				}
				row.generation = ++trees.treeGenerations;
				row.seedOdd = (trees.trees[t].seedOdd & 1u) ^ 1u;
				trees.trees[t] = row;
				family.rowTag[t] = row.generation;
				trees.treeNode[t] = node;
				if (owners.size() <= t)
					owners.resize(std::size_t(t) + 1);
				owners[t] = std::move(owner);
				a_context.RequestSeed({ owners[t], t, row.generation, 2 * t + row.seedOdd });
				it->second = t;
				++trees.treesContentEpoch;
			}
			++trees.treeRefs[it->second];
			current = it->second;
		}

		void Reset(const Api::CoordinatorComponentContext& a_context)
		{
			a_context.HandBack(a_context.State<TreeComponent>().owners);
		}
	}

	Api::TableFamilyId TreeFamilyId()
	{
		return treeFamily;
	}

	const TreeTables& TreesOf(const SceneTables& a_tables)
	{
		static const TreeTables kNone;
		const auto* trees = a_tables.families.Columns<TreeTables>(treeFamily);
		return trees ? *trees : kNone;
	}

	Api::CoordinatorComponentId ComponentId()
	{
		return component;
	}

	void RegisterTables(Api::InstallContext& a_context)
	{
		treeFamily = a_context.RegisterTableFamily({ .name = "trees", .make = &MakeTrees, .assign = &AssignTrees, .clear = &ClearTrees, .recycle = &RecycleTree, .rowsEnd = kNodelessTree, .recordWord = kTreeRecordWord, .rows = &TreeRows });
		component = a_context.RegisterCoordinatorComponent(
			{ .name = "tree-wind",
				.make = &MakeComponent,
				.residency = { .resident = &ListTree, .left = &UnlistTree },
				.retirement = { .reset = &Reset } });
	}
}
