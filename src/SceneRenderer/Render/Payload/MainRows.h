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
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace SceneRenderer::Draws
{
	/** @brief A row holds no addresses, so any backing can take it as is. */
	template <std::size_t Bytes>
	struct RowBytes
	{
		std::array<std::byte, Bytes> bytes{};
	};
	using MaterialRow = RowBytes<kMaterialRowBytes>;
	using PipelineRow = RowBytes<kPipelineRowBytes>;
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
			std::array<std::uint32_t, 8> key{};
			bool written = false;
			bool texturesOk = false;  // every texture the material sets resolved
			std::uint32_t missingTexture = 0;
			std::uint32_t textures = 0;  // t0-t15 the row gives a descriptor (bit per register)
			std::uint32_t samplers = 0;  // s0-s15 likewise
			std::uint32_t features = 0;  // the feature texture slots likewise (Extensions::FeatureTextureRegister)
			std::uint64_t tables = 0;    // a hash of the constant tables its blocks were packed with
			// The pipeline slot of those tables.
			std::uint32_t packedFor = ~0u;
			bool blocksOk = false;  // both blocks fit their places
			// Where the VS block placed TexcoordOffset, which a feature patches on the GPU. ~0 for nowhere.
			std::uint32_t texcoordDword = ~0u;
			std::uint8_t texcoordMask = 0;
			std::array<FramePlacement, Api::kMaxMaterialFrameVariables> frameVariables{};
		};
		struct PipelineState
		{
			std::array<std::uint32_t, 7> key{};
			bool written = false;
			bool blocksOk = false;
			bool shadowMask = false, shadowMaskSampler = false;  // t14, s14 given
		};
		std::vector<MaterialState> materials;
		std::vector<PipelineState> pipelines;
		/** @brief Material rows a frame patch may write, each given a row in the frame's copy. Only MainBuild::Finish writes this. */
		struct AnimatedRows
		{
			std::vector<std::uint32_t> slotOf;  // per animated row: its material slot, ~0u free
			std::vector<std::uint32_t> rowOf;   // per material slot: its animated row, ~0u none
			std::vector<std::uint32_t> free;    // a min-heap of the free rows, stale entries skipped as taken

			static bool Animated(const MaterialState& a_state)
			{
				return a_state.written && a_state.blocksOk &&
				       (a_state.texcoordMask || std::any_of(a_state.frameVariables.begin(), a_state.frameVariables.end(), [](const auto& a_place) { return a_place.mask != 0; }));
			}
			std::uint32_t RowOf(std::uint32_t a_slot) const { return a_slot < rowOf.size() ? rowOf[a_slot] : ~0u; }
			std::uint32_t Count() const { return static_cast<std::uint32_t>(slotOf.size()); }
			std::uint32_t Assign(std::uint32_t a_slot)
			{
				if (const std::uint32_t held = RowOf(a_slot); held != ~0u)
					return held;
				std::uint32_t row = ~0u;
				while (!free.empty() && row == ~0u) {
					std::pop_heap(free.begin(), free.end(), std::greater<>{});
					const std::uint32_t candidate = free.back();
					free.pop_back();
					if (candidate < slotOf.size() && slotOf[candidate] == ~0u)
						row = candidate;
				}
				if (row == ~0u) {
					row = static_cast<std::uint32_t>(slotOf.size());
					slotOf.push_back(~0u);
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
				if (row + 1 == slotOf.size()) {
					while (!slotOf.empty() && slotOf.back() == ~0u)
						slotOf.pop_back();
				} else {
					free.push_back(row);
					std::push_heap(free.begin(), free.end(), std::greater<>{});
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
		// Counts the times every row was cleared. A region whose pairs saw an older count resolves them all.
		std::uint64_t clears = 0;
		bool active = false;
		// Counters since the last report.
		std::uint64_t builds = 0, materialsWritten = 0, pipelinesWritten = 0, resyncs = 0;
		// By which key part moved. The constant tables take two words.
		std::array<std::uint64_t, 8> keyMoved{};
		// Per pipeline slot, so a build rehashes only changed lookup entries.
		struct TablesHashOf
		{
			std::uint64_t instance = 0;
			std::uint32_t version = 0;
			std::uint64_t hash = 0;
		};
		std::vector<TablesHashOf> tablesHashes;
		/** @brief Material slots whose payload products may have moved since the last build. Builder thread only. */
		struct ProductDirty
		{
			std::vector<std::uint32_t> slots;  // unique, in marking order
			std::vector<std::uint8_t> marked;  // per material slot: in slots
			bool every = true;
			LogCursor cursor;  // the tables' material log
			void Mark(std::uint32_t a_slot)
			{
				if (every)
					return;
				if (marked.size() <= a_slot)
					marked.resize(std::size_t(a_slot) + 1, 0);
				if (!marked[a_slot]) {
					marked[a_slot] = 1;
					slots.push_back(a_slot);
				}
			}
			void MarkEvery()
			{
				Clear();
				every = true;
			}
			void Clear()
			{
				for (const std::uint32_t slot : slots)
					marked[slot] = 0;
				slots.clear();
				every = false;
			}
		} productDirty;
		Extensions::PayloadProducts products;
		// Since the last report.
		struct PairStats
		{
			std::uint64_t builds = 0;                 // builds that updated the region's pairs
			std::uint64_t checked = 0;                // pairs the events named
			std::uint64_t resolved = 0;               // of those, resolved again
			std::uint64_t everyPair = 0;              // builds that checked every pair
			std::uint64_t pipelinesMoved = 0;         // pipelines whose witness moved
			std::uint64_t fannedOut = 0, chunks = 0;  // builds that resolved on the pool, and their chunks
			std::uint64_t entriesRewritten = 0;       // region entries Pairs.Inputs rewrote
			std::uint64_t bundles = 0;                // owner bundles made again
			std::uint64_t resyncs = 0, resyncsFannedOut = 0;
			std::uint64_t loopListed = 0;  // the region's loop list, summed over its builds
			double resolveMs = 0, resolveMaxMs = 0, inputsMs = 0, bundleMs = 0;
			std::uint64_t aheads = 0, overlapped = 0;
			double streamsMs = 0, mainMs = 0, stagesMs = 0, shadowMs = 0;
		} pairStats;
	};
	/** @brief Formats the `[DCLF] main pairs` report line and resets the counters. */
	std::string MainPairsReport(MainRows& a_rows);

	struct MaterialRowStage
	{
		const StageLayout& layout;
		std::span<const std::uint8_t> table;
		std::uint64_t group = 0;
		std::uint32_t first = 0;
	};
	/**
	 * @brief Finds where a material row's packed blocks placed the variables the frame owns, which a feature patches on the GPU. Only
	 * components at consecutive packed dwords inside the block count.
	 */
	void PlaceFrameVariables(const MaterialRecord& a_material, std::uint8_t a_kind, const MaterialRowStage& a_vs, const MaterialRowStage& a_ps,
		MainRows::MaterialState& a_state);
}
