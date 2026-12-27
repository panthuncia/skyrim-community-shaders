// The texture transforms' payload product: each main payload's rows that carry TexcoordOffset or a frame variable. Built from the
// previous list plus the slots that moved, and installed for the pool at adoption.

#include "Features/DrawcallLimitFix/Features/TextureTransforms/TextureTransforms.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/MaterialPorts.h"
#include "SceneRenderer/Extensions/PayloadProducts.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Render/Payload/MainRows.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "Utils/Zones.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace DCLF::Features::TextureTransforms
{
	namespace
	{
		// Appends slot m's entries to a_list. Every kept row is listed, moving or not, so a backing's bytes
		// are the frame's value whatever its history.
		void ListSlot(const Draws::MainRows& a_rows, const SceneTables& a_tables, std::uint32_t m, TextureTransformList& a_list)
		{
			const auto& state = a_rows.materials[m];
			if (!state.written || !state.blocksOk)
				return;
			const bool declared = std::any_of(state.frameVariables.begin(), state.frameVariables.end(), [](const auto& a_place) { return a_place.mask != 0; });
			if (!state.texcoordMask && !declared)
				return;
			if (!a_tables.materialSlotKey[m].first)
				return;
			if (state.key[0] != a_tables.materialVersion[m])
				return;
			const std::uint64_t row = std::uint64_t(m) * kMaterialRowBytes;
			if (state.texcoordMask) {
				a_list.entries.push_back({ a_tables.materialSlotKey[m].first, static_cast<std::uint32_t>(row + kMaterialRowVS + std::uint64_t(state.texcoordDword) * 4),
					state.texcoordMask });
				a_list.entrySlots.push_back(m);
			}
			if (!declared)
				return;
			const auto variables = Extensions::FrameVariablesOf(a_tables.materials[m].kind);
			const std::uint32_t pass = a_tables.materialSlotKey[m].second;
			for (std::size_t i = 0; i < variables.size() && i < state.frameVariables.size(); ++i)
				if (const auto& place = state.frameVariables[i]; place.mask) {
					a_list.entries.push_back({ a_tables.materialSlotKey[m].first, static_cast<std::uint32_t>(row + place.rowByte), place.mask,
						variables[i].ComponentsFor(pass).data(), variables[i].WorkingColourFor(pass) });
					a_list.entrySlots.push_back(m);
				}
		}

		/** @brief Whether two builds list the same: the slots that moved had other changes. */
		bool SameEntries(const TextureTransformList& a_left, const TextureTransformList& a_right)
		{
			return a_left.slots == a_right.slots && a_left.entries == a_right.entries && a_left.entrySlots == a_right.entrySlots;
		}

		std::shared_ptr<TextureTransformList> BuildWhole(const Draws::MainRows& a_rows, const SceneTables& a_tables, std::size_t a_slots)
		{
			auto list = std::make_shared<TextureTransformList>();
			list->slots = a_slots;
			for (std::uint32_t m = 0; m < a_slots; ++m)
				ListSlot(a_rows, a_tables, m, *list);
			return list;
		}

		// a_previous with the moved slots listed again and the rest kept in place. The result matches a whole build entry for entry.
		std::shared_ptr<TextureTransformList> BuildFrom(const TextureTransformList& a_previous, const Draws::MainRows& a_rows, const SceneTables& a_tables, std::size_t a_slots,
			std::span<const std::uint32_t> a_moved)
		{
			auto list = std::make_shared<TextureTransformList>();
			const auto& entries = a_previous.entries;
			const auto& entrySlots = a_previous.entrySlots;
			list->entries.reserve(entries.size() + a_moved.size());
			list->entrySlots.reserve(entries.size() + a_moved.size());
			list->slots = a_slots;
			std::size_t at = 0;  // a_previous's next entry to keep
			const auto keep = [&](std::size_t a_end) {
				list->entries.insert(list->entries.end(), entries.begin() + static_cast<std::ptrdiff_t>(at), entries.begin() + static_cast<std::ptrdiff_t>(a_end));
				list->entrySlots.insert(list->entrySlots.end(), entrySlots.begin() + static_cast<std::ptrdiff_t>(at), entrySlots.begin() + static_cast<std::ptrdiff_t>(a_end));
				at = a_end;
			};
			for (const std::uint32_t m : a_moved) {
				keep(static_cast<std::size_t>(std::lower_bound(entrySlots.begin() + static_cast<std::ptrdiff_t>(at), entrySlots.end(), m) - entrySlots.begin()));
				while (at < entries.size() && entrySlots[at] == m)
					++at;
				ListSlot(a_rows, a_tables, m, *list);
			}
			keep(entries.size());
			return list;
		}

		std::shared_ptr<const void> Build(const Api::PayloadProductBuild& a_build)
		{
			DCLF_ZONE("CS.DCLF.BuildMain.TextureTransforms");
			const auto& rows = a_build.rows;
			const auto& tables = a_build.tables;
			const std::size_t slots = std::min({ rows.materials.size(), tables.materials.size(), tables.materialSlotKey.size(), tables.materialVersion.size() });
			std::shared_ptr<const TextureTransformList> list;
			const auto previous =
				a_build.previous && !a_build.everyMaterial ? std::static_pointer_cast<const TextureTransformList>(*a_build.previous) : std::shared_ptr<const TextureTransformList>{};
			if (previous && previous->slots <= slots) {
				// Builds run one at a time on the snapshot builder, so this scratch is kept across them.
				static std::vector<std::uint32_t> moved;
				moved.clear();
				for (const std::uint32_t m : a_build.dirtyMaterials)
					if (m < previous->slots)
						moved.push_back(m);
				for (std::size_t m = previous->slots; m < slots; ++m)
					moved.push_back(static_cast<std::uint32_t>(m));
				std::sort(moved.begin(), moved.end());
				list = previous;
				if (!moved.empty())
					if (auto next = BuildFrom(*previous, rows, tables, slots, moved); !SameEntries(*next, *previous)) {
						next->index.Build(next->entries);
						list = std::move(next);
					}
			} else {
				auto whole = BuildWhole(rows, tables, slots);
				whole->index.Build(whole->entries);
				list = std::move(whole);
			}
			if (list->animatedSlots != rows.animated.slotOf) {
				auto withRows = list == previous ? std::make_shared<TextureTransformList>(*list) : std::const_pointer_cast<TextureTransformList>(list);
				withRows->animatedSlots = rows.animated.slotOf;
				list = std::move(withRows);
			}
			return list;
		}
	}

	void RegisterProduct(Api::InstallContext& a_context)
	{
		a_context.RegisterPayloadProduct({ .name = "texture-transforms", .build = &Build, .install = &InstallList });
	}
}
