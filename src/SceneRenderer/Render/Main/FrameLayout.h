#pragma once

// A main segment's shape (PassFrame), the frame buffers and the decal sort's constants.
// The commits and the shape producer make them, and the render thread records against them. Self-contained so features can include it.

#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelinesRhi.h"
#include "SceneRenderer/Render/Payload/Latched.h"
#include "SceneRenderer/Render/Payload/Versioned.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "Utils/Zones.h"

#include "RenderGraph/ComputeProgram.h"
#include <Render/LatchBlock.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <rhi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace SceneRenderer::Draws
{
	struct ZBucketPlan;
	struct PlainBucketPlan;
	/**
	 * @brief A deferred range's plain draw bucket: one set index's draws, with its plain pipeline, the one it has in the frames that draw
	 * the range's alternate programs (the same pipeline for a key with one program) and its stencil reference. The draws
	 * are at [first, first + capacity) of the main sequences, and the count at countWord of plainCounts.
	 */
	struct DeferredCall
	{
		std::uint32_t set = 0, first = 0, capacity = 0, countWord = 0;
		std::uint8_t stencilRef = 0;
		rhi::PipelineHandle pipeline{}, alternate{};
		bool operator==(const DeferredCall& o) const
		{
			return set == o.set && first == o.first && capacity == o.capacity && countWord == o.countWord && stencilRef == o.stencilRef && pipeline == o.pipeline &&
			       alternate == o.alternate;
		}
	};

	/**
	 * @brief What one segment's passes record against, and nothing that changes every frame. Per-frame values live in the
	 * latch. Replaced only when it changes, so its identity is what a recording is prepared for.
	 */
	struct PassFrame
	{
		std::array<std::uint32_t, kTerrainGroups> terrainCapacity{};
		// MainLayout's. The CPU pipeline draws both. 0 for a scene without such draws.
		std::uint32_t forwardCapacity = 0;
		std::uint32_t refractionCapacity = 0;
		// The colour segment's deferred ranges, bucket by bucket in draw order. A later epoch sharing this shape draws them.
		std::array<std::vector<DeferredCall>, kDeferredRanges> deferred;
		std::uint32_t sequenceDraws = 0, sequenceDecals = 0;
		CullMode cullMode = CullMode::Off;
		std::uint32_t width = 0, height = 0;     // the main pass viewport
		float minDepth = 0.0f, maxDepth = 1.0f;  // the engine uses [0, 0.999998]
		rhi::DescriptorHeapHandle resourceHeap{};
		rhi::DescriptorHeapHandle samplerHeap{};
		IndirectState indirect{};
		// The revision's draw family pipelines, null when a family is not drawn. Recording reads only these, so an epoch's
		// recording stays its revision's whatever the render thread has published since.
		std::array<std::shared_ptr<const FamilyPipelines>, Extensions::kDrawFamilies> families{};
		// A grown layout gets a new latch block in the next set, so a frame in flight keeps reading its own.
		std::shared_ptr<const org::LatchBlock> latch;
		// One Z-prepass call per bucket. Phase 2's ranges are the same, offset by sequenceDraws.
		struct ZCall
		{
			std::uint32_t bucket = 0, first = 0, capacity = 0;
			rhi::PipelineHandle pipeline{};
			// A terrain group 1 bucket's near twin. Drawn into main depth with Terrain Blending's depth offset, then into its
			// terrain depth without.
			bool terrainNear = false;
			// A foliage bucket's pipeline that writes IDs beside the depth, valid with the foliage visibility path.
			rhi::PipelineHandle foliageIds{};
			bool operator==(const ZCall& o) const
			{
				return bucket == o.bucket && first == o.first && capacity == o.capacity && pipeline == o.pipeline && terrainNear == o.terrainNear &&
				       foliageIds == o.foliageIds;
			}
		};
		std::vector<ZCall> zCalls;
		LatchedList latched;
		MainLatchLayout latchLayout;
		// The tables BuildDraws finds each draw's bucket in, and the plain buckets the passes record. Both are part of the shape: a
		// pipeline that starts to draw can change them alone, and the latch's copies are written once per shape. A draw whose pipeline
		// has no bucket there is dropped.
		std::shared_ptr<const ZBucketPlan> zPlan;
		std::shared_ptr<const PlainBucketPlan> plainPlan;

		/** @brief The shape's field list (ShapeFields.h). A member added above must be added here. */
		auto Fields() const
		{
			using enum FieldUse;
			const auto& [terrainCapacity_, forwardCapacity_, refractionCapacity_, deferred_, sequenceDraws_, sequenceDecals_, cullMode_, width_, height_, minDepth_,
				maxDepth_, resourceHeap_, samplerHeap_, indirect_, families_, latch_, zCalls_, latched_, latchLayout_, zPlan_, plainPlan_] = *this;
			return std::make_tuple(FieldOf("latch", latch_), FieldOf("sequenceDraws", sequenceDraws_), FieldOf("sequenceDecals", sequenceDecals_),
				FieldOf("terrainCapacity", terrainCapacity_), FieldOf("forwardCapacity", forwardCapacity_), FieldOf("refractionCapacity", refractionCapacity_),
				FieldOf("cullMode", cullMode_), FieldOf("width", width_), FieldOf("height", height_), FieldOf("minDepth", minDepth_), FieldOf("maxDepth", maxDepth_),
				FieldOf("resourceHeap", resourceHeap_), FieldOf("samplerHeap", samplerHeap_), FieldOf("deferred", deferred_),
				FieldOf("zCalls", zCalls_), FieldOf("latched", latched_), FieldOf("indirect", indirect_), FieldOf<Contents>("families", families_),
				FieldOf<Contents>("zPlan", zPlan_), FieldOf<Contents>("plainPlan", plainPlan_), FieldOf<Implied>("latchLayout", latchLayout_));
		}
		/** @brief Whether a recording and latch tables made for o serve this frame (Producer.cpp). */
		bool SameShape(const PassFrame& o) const;
	};

	// Registered frame data (Api::FrameData) that the draws read at t16 and up: a graph buffer, latched every epoch from its contents.
	struct FrameBuffer
	{
		std::uint32_t textureRegister = 0;
		std::uint32_t stride = 0;
		std::uint32_t elements = 0;
		std::span<const std::byte> (*contents)() = nullptr;
		std::shared_ptr<org::Buffer> copy;

		bool SameShape(const FrameBuffer& a_other) const
		{
			return textureRegister == a_other.textureRegister && stride == a_other.stride && elements == a_other.elements;
		}
	};

	/** @brief A content epoch per kept table, which a build trims that table's journal to. */
	struct TablesContentEpochs
	{
		std::uint64_t objects = 0, extras = 0, geometries = 0;
		bool operator==(const TablesContentEpochs&) const = default;
	};

	/**
	 * @brief ForwardSortCS.hlsl's push constants. BuildDraws appends a bucket's visible decals to its staging half with their sort
	 * key, and the sort writes the sorted half its plain draw reads.
	 */
	struct ForwardSortConstants
	{
		std::uint32_t sequencesIndex;  // the main sequences
		std::uint32_t countIndex;
		std::uint32_t stagingBase;
		std::uint32_t capacity;        // slots per half
		std::uint32_t sequenceStride;  // bytes
		std::uint32_t countOffset;     // the count word's byte offset
	};
	constexpr std::uint32_t kForwardSortConstantWords = sizeof(ForwardSortConstants) / 4;
	constexpr std::uint32_t kForwardSortGroup = 64;  // must match ForwardSortCS.hlsl
	/** @brief Whether a colour shape's deferred range a_range has any bucket. */
	inline bool DeferredRangeDrawn(const PassFrame& a_frame, std::uint32_t a_range) { return a_range < kDeferredRanges && !a_frame.deferred[a_range].empty(); }

	struct PassStats;

	struct IndexPool;
}
