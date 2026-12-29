// A frame row set of the listed trees' nodes as the frame's start had them, two rows per tree slot. TreeWindCS reads it through the depth
// commit's frame row.

#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWind.h"
#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWindScene.h"
#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWindTables.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/LiveReads.h"
#include "SceneRenderer/Extensions/FrameRowSets.h"
#include "SceneRenderer/Extensions/TableFamilies.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Utils/Zones.h"

#include <ORGModuleServices/Async/PublishedValue.h>

#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace DCLF::Features::TreeWind
{
	namespace
	{
		/** @brief a_node is a BSLeafAnimNode or a BSTreeNode. */
		void TreeStaticOfNode(const void* a_node, TreeStatic& a_out)
		{
			a_out = {};
			const void* node = a_node;
			const auto* bytes = static_cast<const std::byte*>(node);
			std::memcpy(a_out.position, bytes + 0xA0, sizeof(a_out.position));
			a_out.leafFrequency = Engine::At<const float>(node, 0x160);
			a_out.timer = Engine::At<const float>(node, 0x164);
			// SetupGeometry writes it when the engine draws the tree itself.
			a_out.previousTimer = Engine::At<const float>(node, 0x168);
			a_out.amplitude = Engine::At<const float>(node, 0x15c);
			// Only a tree form's reference (+0xF8, base form +0x40) loads through QueuedTree, which alone puts nodes on the tree manager's lists. Other
			// forms can use the same models, are never advanced, and end before +0xB0, so a read there would return another allocation's bytes.
			// The manager picks the list by exact class: a BSLeafAnimNode goes on the animation list, a BSTreeNode on the tree list, advanced only in the
			// near loop, when its form has bones (+0xB8). The near list's count cap is not replicated. The engine also wants either one seen by the last
			// main cull, which nothing sets here, so its clock runs while hidden too and only shifts its phase.
			const auto* holder = *reinterpret_cast<const std::byte* const*>(bytes + 0xF8);
			const auto* form = holder ? *reinterpret_cast<const RE::TESForm* const*>(holder + 0x40) : nullptr;
			if (!form || form->GetFormType() != RE::FormType::Tree)
				return;
			const auto* tree = reinterpret_cast<const std::byte*>(form);
			if (Engine::RttiIs(node, "BSTreeNode"))
				a_out.animated = *reinterpret_cast<const void* const*>(tree + 0xB8) ? 1u : 0u;
			else
				a_out.animated = Engine::RttiIs(node, "BSLeafAnimNode") ? 1u : 0u;
			if (a_out.animated)
				a_out.modelAmplitude = *reinterpret_cast<const float*>(tree + 0xB0);
		}

		Api::FrameRowSetId pool;  // install

		struct SeedInput
		{
			std::vector<std::pair<std::uint32_t, TreeStatic>> values;
			std::uint32_t rows = 0;
		};

		// Game half. The rows never shrink.
		std::vector<std::pair<std::uint32_t, TreeStatic>> unsent;
		std::uint32_t seedRows = 0;
		std::shared_ptr<const SeedInput> idle;

		KeptWholeArray<TreeStatic> seeds;
		// For StillListings.
		std::vector<std::uint32_t> still;
		bool stillChanged = false;
		org::async::PublishedValue<const std::vector<std::uint32_t>> stillShared;

		/** The main thread's tree manager and culls write these fields, and none runs at the ticket's start, so the held nodes are read here. */
		void FrameStart(const Api::FrameRowSetFrameStart& a_start)
		{
			const Engine::LiveReads::HookScope hook;
			FrameGlobals::Scope scope(a_start.globals);
			for (const auto& seed : Scene::FrameView::Get().TakeComponentSeeds(ComponentId())) {
				if (!seed.node)
					continue;
				TreeStatic row;
				TreeStaticOfNode(seed.node.get(), row);
				row.generation = seed.generation;
				row.seedOdd = seed.row & 1u;
				unsent.emplace_back(seed.row, row);
				seedRows = std::max(seedRows, seed.row + 1);
			}
		}

		// Game half.
		Api::FrameValueInput Kick(const Api::FrameRowSetKick&)
		{
			DCLF_ZONE("CS.DCLF.FV.Kick.TreeSeeds");
			if (!unsent.empty())
				return { std::make_shared<const SeedInput>(SeedInput{ std::exchange(unsent, {}), seedRows }) };
			if (!idle || idle->rows != seedRows)
				idle = std::make_shared<const SeedInput>(SeedInput{ {}, seedRows });
			return { idle };
		}

		void Sample(Api::FrameRowSetProducer& a_producer)
		{
			a_producer.BeginBuild(seeds);
			auto& trees = seeds.Mutable();
			const auto* input = a_producer.Input<SeedInput>();
			const std::uint32_t rows = input ? input->rows : 0u;
			if (trees.size() < rows) {
				const std::size_t first = trees.size();
				trees.resize(rows, TreeStatic{});
				seeds.MarkRange(first, rows - first);
			}
			std::uint64_t seeded = 0;
			if (input)
				for (const auto& [at, row] : input->values) {
					if (at >= trees.size())
						continue;
					trees[at] = row;
					seeds.Mark(at);
					still.resize(trees.size());
					if (const std::uint32_t listing = row.animated ? 0u : row.generation; still[at] != listing) {
						still[at] = listing;
						stillChanged = true;
					}
					++seeded;
				}
			a_producer.NoteSeeded(seeded);
		}

		void Send(Api::FrameRowSetProducer& a_producer)
		{
			a_producer.Send(seeds);
			if (std::exchange(stillChanged, false))
				stillShared.Publish(std::make_shared<const std::vector<std::uint32_t>>(still));
		}
	}

	void RegisterSeeds(Api::InstallContext& a_context)
	{
		// A seed's row is 2 * tree + odd.
		pool = a_context.RegisterFrameRowSet({ .name = "tree-seeds", .stride = sizeof(TreeStatic), .frameStart = &FrameStart, .kick = &Kick, .sample = &Sample, .send = &Send, .require = [](const Api::FrameRowSetRequirements& a_requirements) -> std::uint64_t {
												  return 2ull * Extensions::TableFamilyRows(a_requirements.tables.families, TreeFamilyId());
											  } });
	}

	std::shared_ptr<const std::vector<std::uint32_t>> StillListings() { return stillShared.Load(); }

	std::uint32_t SeedsIndex()
	{
		return Extensions::FrameRowSetIndex(pool);
	}
}
