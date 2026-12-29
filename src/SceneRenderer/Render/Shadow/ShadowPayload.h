#pragma once

#include "SceneRenderer/Render/Payload/KeptStores.h"
#include "SceneRenderer/Render/Resources/FrameSlots.h"
#include "SceneRenderer/Render/Shadow/ShadowFrame.h"

// The shadow build makes the payload on DCLF's thread pool and the shadow epoch commits it on the render thread.

namespace SceneRenderer::Draws
{
	/** @brief A 256-byte row of the shadow material table: the Utility shader's PerMaterial block (b1), then the diffuse index. Row 0 serves
	 * every caster without alpha testing. */
	struct ShadowMaterialRow
	{
		std::array<float, 4> texcoord{};  // offset xy, scale zw
		std::uint32_t diffuse = 0;
		std::array<std::uint32_t, 59> unused{};

		bool operator==(const ShadowMaterialRow& o) const { return texcoord == o.texcoord && diffuse == o.diffuse; }
	};
	static_assert(sizeof(ShadowMaterialRow) == kConstantAlignment && offsetof(ShadowMaterialRow, diffuse) == kShadowRowDiffuseOffset);

	/** @brief A shadow mode's rasterizer states, sorted, by caster class. A caster needs its pipeline ready under every state of its class. */
	struct ModeRasterStates
	{
		std::vector<std::uint32_t> casters, volumetric;

		void Add(std::uint32_t a_state, bool a_volumetric)
		{
			auto& ids = a_volumetric ? volumetric : casters;
			if (const auto it = std::lower_bound(ids.begin(), ids.end(), a_state); it == ids.end() || *it != a_state)
				ids.insert(it, a_state);
		}
		/** @brief Removes a_state. Returns which class held it: bit 0 the casters, bit 1 the volumetric. */
		std::uint32_t Remove(std::uint32_t a_state)
		{
			std::uint32_t held = 0;
			for (std::uint32_t c = 0; c < 2; ++c) {
				auto& ids = c ? volumetric : casters;
				if (const auto it = std::lower_bound(ids.begin(), ids.end(), a_state); it != ids.end() && *it == a_state) {
					ids.erase(it);
					held |= 1u << c;
				}
			}
			return held;
		}
		const std::vector<std::uint32_t>& Of(bool a_volumetric) const { return a_volumetric ? volumetric : casters; }
		bool Empty() const { return casters.empty() && volumetric.empty(); }
		std::vector<std::uint32_t> All() const
		{
			std::vector<std::uint32_t> all;
			std::set_union(casters.begin(), casters.end(), volumetric.begin(), volumetric.end(), std::back_inserter(all));
			return all;
		}
		bool operator==(const ModeRasterStates&) const = default;
	};

	struct ShadowInputs
	{
		std::uint32_t frameNumber = 0;
		std::array<bool, kShadowModeCount> modeUsed{};
		std::array<ModeRasterStates, kShadowModeCount> modeRasterStates{};
		// The sun's full-frustum processes as the engine's cull (AE 108492) just used them. An object outside all of them is never a
		// candidate for the sun's cascades.
		std::vector<SunEntryProcess> sunEntryProcesses;
		ResourceAddresses addresses{};
		std::vector<std::byte> sharedData, featureData;
		std::uint32_t tablesGeneration = 0;
		// How far back the journals must keep changes. 0 means send everything whole.
		std::uint64_t inputsOldestContentEpoch = 0;
		std::uint64_t materialRowsOldestContentEpoch = 0;
		// The frame's TexcoordOffset buffer and its flip count, for WriterPublish::TexcoordsAt.
		std::uint32_t textureBuffer = 0;
		std::uint64_t textureFlips = 0;
	};

	struct ShadowPayload
	{
		ShadowInputs inputs;
		std::vector<std::shared_ptr<const void>> bindingOwners;
		std::shared_ptr<const StreamViews> streams;
		DrawBindings frameRecord{};  // every texture and sampler except the diffuse
		KeptView<ShadowMaterialRow> materialRows;
		// One list for every mode: the kept region, then the per-frame inputs such as face shapes.
		KeptView<DrawInput> regionInputs;
		std::vector<DrawInput> inputList;
		std::array<std::uint32_t, kShadowModeCount> modeBits{};
		std::array<std::uint32_t, kShadowModeCount> modeInputs{};  // for the report
		// The main payloads' per-frame tail sits between the region and the shadow inputs. Shadow views scan it too, and their view bits pick
		// their own.
		std::size_t mainTail = 0;
		std::size_t RegionCount() const { return regionInputs.Count(); }
		/** @brief How many inputs each view's dispatch scans. */
		std::size_t Inputs() const { return RegionCount() + mainTail + inputList.size(); }
		std::size_t ModeInputs(std::uint32_t a_mode) const { return modeInputs[a_mode]; }
		template <class F>
		void ForEachInput(F&& a_visit) const
		{
			if (regionInputs.elements)
				for (const auto& input : *regionInputs.elements)
					a_visit(input);
			for (const auto& input : inputList)
				a_visit(input);
		}
		template <class F>
		void ForEachInput(std::uint32_t a_mode, F&& a_visit) const
		{
			const std::uint32_t bits = modeBits[a_mode];
			ForEachInput([&](const DrawInput& a_input) {
				if (a_input.view.mask & bits)
					a_visit(a_input);
			});
		}
		GeometryDrawsOut geometries;
		// Into the published tables, which outlive the payload.
		std::span<const Api::VertexStreamRow> streamRows;
		std::uint32_t skippedTexture = 0, skippedPipeline = 0, deferredPipelines = 0;
		// Set members a mode could not draw. A defect, because nothing else draws them.
		std::uint32_t setWaiting = 0;
		std::string setWaitingFirst;  // the first one, and why

		void Reset()
		{
			setWaiting = 0;
			setWaitingFirst.clear();
			frameRecord = {};
			materialRows.Reset();
			bindingOwners.clear();
			inputList.clear();
			regionInputs = {};
			mainTail = 0;
			modeBits = {};
			modeInputs = {};
			geometries.Reset();
			streams.reset();
			streamRows = {};
			skippedTexture = skippedPipeline = deferredPipelines = 0;
		}
	};

	struct ShadowViewLayout
	{
		std::uint32_t slot = 0, modeIndex = 0, target = 0, slice = 0;
		std::uint32_t x = 0, y = 0, width = 0, height = 0;
		std::uint32_t rasterState = 0;
		bool operator==(const ShadowViewLayout&) const = default;
	};
	std::vector<ShadowViewLayout> LayoutOf(const ShadowFrame& a_frame);

	/** @brief Per mode, the most draws the scene's objects can cast. It bounds every frame's payload. */
	struct ShadowBounds
	{
		std::array<std::uint32_t, kShadowModeCount> modeDraws{};
		std::array<std::vector<std::uint32_t>, kShadowModeCount> keySlotDraws;
	};
	ShadowBounds ShadowBoundsOf(const DrawBoundStore& a_bound, const Lookups& a_lookups);

	/** @brief Everything the shadow shape is made from. The views are the placements, then the occlusion maps. */
	struct ShadowShapeInputs
	{
		rhi::DescriptorHeapHandle resourceHeap{}, samplerHeap{};
		ShadowIndirectState indirect{};
		std::vector<ShadowViewLayout> views;
		std::vector<RowBuckets> rows;  // per view
		ShadowBounds bounds;
		ShadowCapacity capacity;
		std::uint64_t viewBlocks = 0;
		std::shared_ptr<const ShadowFrame> previous;  // slot capacities only grow from it
		LatchedList latched;
		std::shared_ptr<const org::LatchBlock> latch, zeros;
		ShadowLatchLayout latchLayout;
		std::shared_ptr<const std::vector<ShadowSlotEntry>> slotLayouts;
	};
	std::shared_ptr<ShadowFrame> MakeShadowShape(const ShadowResources& a_resources, const ShadowShapeInputs& a_in);
	std::vector<LatchedCopy> ShadowLatchedLayout(const ShadowResources& a_resources);
	/** @brief Offsets in the shadow constants. The sizes are fixed for the session. A block CS does not have reads the zero block. */
	struct ShadowArenaBlocks
	{
		std::uint64_t zeros = 0, sharedData = 0, featureData = 0;
		std::uint32_t sharedBytes = 0, featureBytes = 0;
	};
	ShadowArenaBlocks ShadowArenaBlocksOf();
}
