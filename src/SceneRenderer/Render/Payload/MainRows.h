#pragma once

// DCLF's pool writes the main pass's rows and the render thread's commit reads them. Features include this header directly, so it must
// stay self-contained.

#include "SceneRenderer/Extensions/MaterialPorts.h"
#include "SceneRenderer/Extensions/PayloadProducts.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Runtime/KeptState.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace SceneRenderer
{
	struct SceneTables;
}

namespace SceneRenderer::Draws
{
	/** @brief A row holds no addresses, so any backing can take it as is. */
	template <std::size_t Bytes>
	struct RowBytes
	{
		std::array<std::byte, Bytes> bytes{};
	};
	// Types of their own, also when both have the same size.
	struct MaterialRow : RowBytes<kMaterialRowBytes>
	{};
	struct PipelineRow : RowBytes<kPipelineRowBytes>
	{};
	inline MaterialRowHeader& HeaderOf(MaterialRow& a_row) { return *reinterpret_cast<MaterialRowHeader*>(a_row.bytes.data() + kMaterialRowHeader); }
	inline PipelineRowHeader& HeaderOf(PipelineRow& a_row) { return *reinterpret_cast<PipelineRowHeader*>(a_row.bytes.data() + kPipelineRowHeader); }

	/** @brief The main pass's rows, shared by both segments and kept across frames. A row is rewritten only when its key changes. */
	struct MainRows
	{
		KeptArray<MaterialRow> material;
		KeptArray<PipelineRow> pipeline;
		/** @brief Where a row's block placed a frame variable, with a mask bit per component. */
		struct FramePlacement
		{
			std::uint16_t rowByte = 0;
			std::uint8_t mask = 0;  // 0: not placed
			bool operator==(const FramePlacement&) const = default;
		};
		struct MaterialState
		{
			std::array<std::uint32_t, 3> key{};  // the material's, lookup's and shared lookups' versions
			bool written = false;                // false while its textures are not resolved
			// Where the VS block placed TexcoordOffset, which a feature patches on the GPU. ~0 for nowhere.
			std::uint32_t texcoordDword = ~0u;
			std::uint8_t texcoordMask = 0;
			std::array<FramePlacement, Api::kMaxMaterialFrameVariables> frameVariables{};
		};
		struct PipelineState
		{
			std::array<std::uint32_t, 6> key{};
			bool written = false;
		};
		std::vector<MaterialState> materials;
		std::vector<PipelineState> pipelines;
		/** @brief Material rows a frame patch may write, each given a row in the frame's copy. Only MainBuild::Finish writes this. */
		struct AnimatedRows
		{
			std::vector<std::uint32_t> slotOf;  // per animated row: its material slot, ~0u free
			std::vector<std::uint32_t> rowOf;   // per material slot: its animated row, ~0u none
			std::set<std::uint32_t> free;       // below slotOf's end, reused lowest first so the rows stay dense

			static bool Animated(const MaterialState& a_state)
			{
				return a_state.written &&
				       (a_state.texcoordMask || std::any_of(a_state.frameVariables.begin(), a_state.frameVariables.end(), [](const auto& a_place) { return a_place.mask != 0; }));
			}
			std::uint32_t RowOf(std::uint32_t a_slot) const { return a_slot < rowOf.size() ? rowOf[a_slot] : ~0u; }
			std::uint32_t Count() const { return static_cast<std::uint32_t>(slotOf.size()); }
			std::uint32_t Assign(std::uint32_t a_slot)
			{
				if (const std::uint32_t held = RowOf(a_slot); held != ~0u)
					return held;
				std::uint32_t row = static_cast<std::uint32_t>(slotOf.size());
				if (free.empty()) {
					slotOf.push_back(~0u);
				} else {
					row = *free.begin();
					free.erase(free.begin());
				}
				slotOf[row] = a_slot;
				if (rowOf.size() <= a_slot)
					rowOf.resize(std::size_t(a_slot) + 1, ~0u);
				rowOf[a_slot] = row;
				return row;
			}
			void Release(std::uint32_t a_slot)
			{
				const std::uint32_t row = RowOf(a_slot);
				if (row == ~0u)
					return;
				rowOf[a_slot] = ~0u;
				slotOf[row] = ~0u;
				free.insert(row);
				while (!slotOf.empty() && slotOf.back() == ~0u) {
					slotOf.pop_back();
					free.erase(static_cast<std::uint32_t>(slotOf.size()));
				}
			}
			void Clear()
			{
				slotOf.clear();
				rowOf.clear();
				free.clear();
			}
		} animated;
		const void* identity = nullptr;
		std::uint32_t generation = 0;  // the tables generation its rows were written for
		// A build writes the materials these logs name, and every one after a log it cannot continue or another shared version.
		LogCursor materialCursor, lookupCursor;
		std::uint32_t sharedVersion = 0;
		bool active = false;
		// Counters since the last report.
		std::uint64_t builds = 0, materialsWritten = 0, pipelinesWritten = 0, resyncs = 0;
		/** @brief Material slots whose payload products may have moved since the last build. Builder thread only. */
		struct ProductDirty : MarkedList
		{
			bool every = true;
			LogCursor cursor;  // the tables' material log
			void Mark(std::uint32_t a_slot)
			{
				if (!every)
					Add(a_slot);
			}
			void MarkEvery()
			{
				Clear();
				every = true;
			}
			void Clear()
			{
				MarkedList::Clear();
				every = false;
			}
		} productDirty;
		Extensions::PayloadProducts products;
		// Since the last report.
		struct BuildStats
		{
			std::uint64_t entriesRewritten = 0;  // region entries whose pipeline moved in the pipeline set
			std::uint64_t resyncs = 0, resyncsFannedOut = 0;
			std::uint64_t aheads = 0, overlapped = 0;
			double streamsMs = 0, mainMs = 0, stagesMs = 0, shadowMs = 0;
		} stats;
	};
	/** @brief Formats the `[DCLF] main build` report line and resets the counters. */
	std::string MainBuildReport(MainRows& a_rows);

	/** @brief One constant block of a row: a stage's variables and their places (ConstantPlaces). */
	struct RowBlock
	{
		const StageLayout& layout;
		std::span<const std::uint8_t> places;
		std::uint64_t group = 0;
		std::uint32_t first = 0;
	};
	/** @brief A material row's block for one stage. */
	RowBlock MaterialBlockOf(std::uint8_t a_kind, std::uint32_t a_pass, bool a_pixel);
	/**
	 * @brief Finds where a material row's packed blocks placed the variables the frame owns, which a feature patches on the GPU. Only
	 * components at consecutive packed dwords inside the block count.
	 */
	void PlaceFrameVariables(const MaterialRecord& a_material, std::uint8_t a_kind, const RowBlock& a_vs, const RowBlock& a_ps,
		MainRows::MaterialState& a_state);

	/**
	 * @brief How many variables of the tables' materials the frame owns, before their rows are written, so a revision's buffers have room for
	 * all that its build lists. A material whose textures are not resolved yet counts, though the build leaves it out. The snapshot
	 * builder's.
	 */
	class FrameVariableCounts
	{
	public:
		/** @brief Counts the materials that changed since the last call. */
		void Follow(const SceneTables& a_tables, std::uint32_t a_generation);
		std::uint32_t Variables() const { return variables; }
		/**
		 * @brief The most rows that the frame's copy has after the next build. A build takes free rows first and makes one only when none is
		 * free, so the copy ends no larger than it was, or as large as the materials in it.
		 */
		std::uint32_t AnimatedRows(const MainRows& a_rows) const { return std::max(a_rows.animated.Count(), materials); }

	private:
		std::vector<std::uint8_t> perSlot;  // a material slot's variables
		std::uint32_t variables = 0, materials = 0;
		std::uint32_t generation = 0;
		LogCursor cursor;
	};
}
