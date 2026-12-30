#pragma once

// DCLF's draw pipelines and the layout constants (push words, row layouts, texture registers) that must match the shaders.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <dxgiformat.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "RenderGraph/BufferRef.h"
#include "SceneRenderer/Api/Views.h"
#include "SceneRenderer/Gpu/Pipelines/FramePush.h"
#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "SceneRenderer/Scene/Model/Records.h"
#include "SceneRenderer/Shading/ConstantEvaluator.h"

namespace SceneRenderer
{
	inline constexpr std::uint32_t kConstantBufferRegisters = 14;
	// The frame push words: the frame record's address and its ref (Common/DCLFFrameRecord.hlsli), then the first heap slots of the pass-wide
	// blocks' table (FrameBlockViews::TableBase) and, on D3D12, the frame textures' table (FrameTextureTables).
	inline constexpr std::uint32_t kFramePushRecord = 0;
	inline constexpr std::uint32_t kFramePushRecordRef = 2;
	inline constexpr std::uint32_t kFramePushBlocks = 4;
	inline constexpr std::uint32_t kFramePushTextures = 5;
	inline constexpr std::uint32_t kFramePushWords = 6;
	// Pass-wide blocks, in the frame push words' order. Read through uniform buffer descriptors, because blocks read by
	// address cost the colour pixel stage about 40 registers on NVIDIA.
	inline constexpr std::uint32_t kFrameBlocks = std::popcount(kFramePushVS) + std::popcount(kFramePushPS);
	// A block table ends with the frame record as a uniform buffer.
	inline constexpr std::uint32_t kFrameTableRecord = kFrameBlocks;
	inline constexpr std::uint32_t kFrameTableSlots = kFrameBlocks + 1;
	// A draw's push words. They must match DCLFPushData in DCLFObjects.hlsli. BasicRHI needs pushed addresses at even words, hence the
	// unused word 13.
	inline constexpr std::uint32_t kDrawPushPipelineRow = 0, kDrawPushMaterialRow = 2, kDrawPushObject = 4, kDrawPushVertexBuffer = 5, kDrawPushStreamBuffer = 9,
								   kDrawPushTechniquePS = 14, kDrawPushGeometryVS = 16, kDrawPushGeometryPS = 18, kDrawPushPermutation = 20, kDrawPushMaterialPS = 22,
								   kDrawPushArgumentWords = 24, kDrawPushWords = 24;
	static_assert(kDrawPushWords % 2 == 0 && kDrawPushArgumentWords <= kDrawPushWords);
	static_assert(kDrawPushPipelineRow % 2 == 0 && kDrawPushMaterialRow % 2 == 0 && kDrawPushTechniquePS % 2 == 0 && kDrawPushGeometryVS % 2 == 0 &&
				  kDrawPushGeometryPS % 2 == 0 && kDrawPushPermutation % 2 == 0 && kDrawPushMaterialPS % 2 == 0);
	// Push word w is sequence byte 4 + 4w.
	static_assert(offsetof(DrawSequence, pipelineRowAddress) == 4 + 4 * kDrawPushPipelineRow && offsetof(DrawSequence, materialRowAddress) == 4 + 4 * kDrawPushMaterialRow &&
				  offsetof(DrawSequence, objectIndex) == 4 + 4 * kDrawPushObject && offsetof(DrawSequence, vertexBufferRef) == 4 + 4 * kDrawPushVertexBuffer &&
				  offsetof(DrawSequence, streamBufferRef) == 4 + 4 * kDrawPushStreamBuffer &&
				  offsetof(DrawSequence, psTechniqueAddress) == 4 + 4 * kDrawPushTechniquePS && offsetof(DrawSequence, vsGeometryAddress) == 4 + 4 * kDrawPushGeometryVS &&
				  offsetof(DrawSequence, psGeometryAddress) == 4 + 4 * kDrawPushGeometryPS && offsetof(DrawSequence, permutationAddress) == 4 + 4 * kDrawPushPermutation &&
				  offsetof(DrawSequence, psMaterialAddress) == 4 + 4 * kDrawPushMaterialPS &&
				  offsetof(DrawSequence, indexBufferAddress) == 4 + 4 * kDrawPushArgumentWords);
	// D3D12's SV_InstanceID does not count the first instance, so below Shader Model 6.8 plain draws push it (DCLFInstanceWord).
	inline constexpr std::uint32_t kDrawPushInstance = 23;
	static_assert(kDrawPushInstance < kDrawPushWords);
	// Z-prepass plain draws share a call per depth pipeline, so rows are read per draw through the sequence.
	inline constexpr std::uint32_t kZDrawPushSequences = 0;
	// Terrain Blending's depth offset (Utility.hlsl OFFSET_DEPTH), 1 for a terrain twin bucket's call.
	inline constexpr std::uint32_t kZDrawPushOffsetDepth = 4;
	inline constexpr std::uint32_t kShadowDrawPushSequences = 0, kShadowDrawPushMaterialRows = 2, kShadowDrawPushVertexLayout = 4;
	// CPU-driven direct draws push the per-frame object word, which the resident sequence does not hold. The GPU path pushes 0 for both.
	inline constexpr std::uint32_t kDirectDrawPushObjectWord = 6, kDirectDrawPushFlags = 7;
	inline constexpr std::uint32_t kDirectFlagObjectWord = 1;
	// The sequence holds rows as offsets from bases pushed once per list.
	inline constexpr std::uint32_t kDirectFlagRelativeRows = 2;
	inline constexpr std::uint32_t kDirectDrawPushRowBases = 8;
	static_assert(kDirectDrawPushObjectWord > kZDrawPushOffsetDepth && kDirectDrawPushObjectWord >= kShadowDrawPushVertexLayout + 2 && kDirectDrawPushFlags < kDrawPushWords);
	static_assert(kDirectDrawPushRowBases > kDirectDrawPushFlags && kDirectDrawPushRowBases + 4 <= kDrawPushWords);
	// The frame's copy of the animated material rows. Matches BuildDrawsCS's MaterialRowAddress.
	inline constexpr std::uint32_t kDirectDrawPushAnimatedRows = kDirectDrawPushRowBases + 4;
	static_assert(kDirectDrawPushAnimatedRows + 2 <= kDrawPushWords);
	// The draw's instance names its record in the frame slot's draw buffer.
	inline constexpr std::uint32_t kDirectFlagDrawRecords = 4;
	inline constexpr std::uint32_t kDirectDrawPushDrawRecords = kDirectDrawPushAnimatedRows + 2;
	static_assert(kDirectDrawPushDrawRecords + 2 <= kDrawPushWords && kDirectDrawPushDrawRecords % 2 == 0);
	// A row at or past this count draws the installed row.
	inline constexpr std::uint32_t kDirectDrawPushAnimatedRowCount = kDirectDrawPushDrawRecords + 2;
	static_assert(kDirectDrawPushAnimatedRowCount < kDrawPushInstance);
	// With bound rows (Backend::BoundDrawRows), the addresses the layout binds as constant buffers. Only direct draws push them.
	inline constexpr std::uint32_t kDrawPushBoundRows = kDirectDrawPushAnimatedRowCount + 2;
	inline constexpr std::uint32_t kDrawPushBoundRowWords = 4;
	static_assert(kDrawPushBoundRows % 2 == 0 && kDrawPushBoundRows + kDrawPushBoundRowWords <= kDrawPushInstance);
	/** @brief sizeof(IndirectDraw) (Direct/Recorder.h). */
	inline constexpr std::uint32_t kIndirectDrawBytes = 28;
	inline constexpr std::uint32_t kSequenceDrawOffset = 116;
	static_assert(offsetof(DrawSequence, indexCount) == kSequenceDrawOffset);
	/** @brief With bound rows, a plain draw's arguments start with its rows' addresses, in place of the index buffer view it does not read. */
	inline constexpr std::uint32_t kSequenceBoundRowsOffset = kSequenceDrawOffset - 16;
	static_assert(offsetof(DrawSequence, indexBufferAddress) == kSequenceBoundRowsOffset);
	// The shadow views' layout. A draw pushes its material row address and object word. The rest is pushed once per view.
	inline constexpr std::uint32_t kShadowPushWords = 14;
	inline constexpr std::uint32_t kShadowPushFrameRecord = 0, kShadowPushFrameRecordRef = 2, kShadowPushViewBlock = 4, kShadowPushPerFrame = 6, kShadowPushZeros = 8,
								   kShadowPushSharedData = 10, kShadowPushFeatureData = 12;
	// D3D12 only: the frame record's constant buffer view. SharedData's word is a view index there and leaves this one free.
	inline constexpr std::uint32_t kShadowPushRecordView = kShadowPushSharedData + 1;
	static_assert(kShadowPushFrameRecordRef == kFramePushRecordRef, "Common/DCLFFrameRecord.hlsli reads both at one word");
	inline constexpr std::uint32_t kPerFrameVertexRegister = 12;  // ViewProj at c8
	inline constexpr std::uint32_t kSharedDataRegister = 5;
	inline constexpr std::uint32_t kFeatureDataRegister = 6;
	inline constexpr std::uint32_t kShadowRowDiffuseOffset = 16;

	// The main pass's rows. A draw names one material row and one pipeline row. They hold no addresses, so their bytes are the same in any backing.
	inline constexpr std::uint32_t kMaterialRowBytes = 1024;
	inline constexpr std::uint32_t kMaterialRowVS = 0, kMaterialRowPS = 256, kMaterialRowHeader = 768;
	inline constexpr std::uint32_t kMaterialRowVSBytes = 256, kMaterialRowPSBytes = 512;
	struct MaterialRowHeader
	{
		// Index among the version's animated rows, or ~0u. The pulled stages read these fields at fixed offsets.
		std::uint32_t animatedRow = ~0u;
		// For texture streaming's feedback.
		std::uint32_t feedbackSlot = 0;
		RenderGraph::BufferRef feedbackRef;
		std::uint32_t textures[kPixelTextureSlots]{};
		std::uint32_t samplers[16]{};
		std::uint32_t features[Extensions::kFeatureTextureSlots]{};
		std::uint32_t featureFlags = 0;
		std::uint32_t reserved = 0;
		RenderGraph::BufferRef heightBounds;  // DCLF::HeightBounds of the height texture, or null
	};
	static_assert(kMaterialRowHeader + sizeof(MaterialRowHeader) <= kMaterialRowBytes);
	// Must match DCLFMaterialTextureIndex in DCLFObjects.hlsli.
	static_assert(offsetof(MaterialRowHeader, textures) == 16 && offsetof(MaterialRowHeader, samplers) == 80 && offsetof(MaterialRowHeader, features) == 16 + 4 * 32 &&
				  offsetof(MaterialRowHeader, featureFlags) == 216 && offsetof(MaterialRowHeader, heightBounds) == 224);
	inline constexpr std::uint32_t kPipelineRowBytes = 2048;
	inline constexpr std::uint32_t kPipelineRowTechniqueVS = 0, kPipelineRowTechniquePS = 256, kPipelineRowGeometryVS = 512, kPipelineRowGeometryPS = 768,
								   kPipelineRowPermutation = 1280, kPipelineRowHeader = 1536;
	inline constexpr std::uint32_t kPipelineRowTechniqueBytes = 256, kPipelineRowGeometryVSBytes = 256, kPipelineRowGeometryPSBytes = 512;
	struct PipelineRowHeader
	{
		std::uint64_t reserved[6]{};
		std::uint32_t shadowMask = 0;         // t14
		std::uint32_t shadowMaskSampler = 0;  // s14
		std::uint64_t vertexLayout = 0;       // decoded by a pulled vertex stage
	};
	static_assert(kPipelineRowHeader + sizeof(PipelineRowHeader) <= kPipelineRowBytes);
	static_assert(offsetof(PipelineRowHeader, shadowMask) == 48 && offsetof(PipelineRowHeader, vertexLayout) == 56);  // DCLFPipeline*Index
	// Vulkan's PhysicalStorageBuffer loads assume 16-byte alignment, and D3D12's constant buffer views need 256.
	static_assert(kPipelineRowBytes % 256 == 0 && kMaterialRowBytes % 256 == 0);
	static_assert(kPipelineRowTechniqueVS % 256 == 0 && kPipelineRowTechniquePS % 256 == 0 && kPipelineRowGeometryVS % 256 == 0 &&
				  kPipelineRowGeometryPS % 256 == 0 && kPipelineRowPermutation % 256 == 0 && kMaterialRowVS % 256 == 0 && kMaterialRowPS % 256 == 0);
	/** @brief The block addresses, as BuildDrawsCS writes them. */
	inline void SetSequenceBlocks(DrawSequence& a_sequence)
	{
		a_sequence.psTechniqueAddress = a_sequence.pipelineRowAddress + kPipelineRowTechniquePS;
		a_sequence.vsGeometryAddress = a_sequence.pipelineRowAddress + kPipelineRowGeometryVS;
		a_sequence.psGeometryAddress = a_sequence.pipelineRowAddress + kPipelineRowGeometryPS;
		a_sequence.permutationAddress = a_sequence.pipelineRowAddress + kPipelineRowPermutation;
		a_sequence.psMaterialAddress = a_sequence.materialRowAddress + kMaterialRowPS;
	}
	inline constexpr std::uint32_t kTextureRegisters = 128;
	inline constexpr std::uint32_t kSamplerRegisters = 16;
	/** @brief The per-object record buffer. At the top of the range because the engine binds nothing there. */
	inline constexpr std::uint32_t kObjectBufferRegister = kTextureRegisters - 1;
	/** @brief The objects' extras rows. */
	inline constexpr std::uint32_t kExtrasBufferRegister = kTextureRegisters - 2;
	/** @brief The character light's noise, which the engine binds at t11. It alternates every frame, so the frame record supplies it. */
	inline constexpr std::uint32_t kCharacterLightRegister = kTextureRegisters - 3;
	// t124 is a feature's frame binding.
	/** @brief The objects' placement rows. */
	inline constexpr std::uint32_t kPlacementBufferRegister = kTextureRegisters - 5;
	/** @brief The frame's bone palettes. */
	inline constexpr std::uint32_t kPaletteBufferRegister = kTextureRegisters - 6;
	/** @brief The objects' shading rows by slot. */
	inline constexpr std::uint32_t kShadingBufferRegister = kTextureRegisters - 7;
	/** @brief Fade states and fade root rows. Unbound reads generation 0, no fade. */
	inline constexpr std::uint32_t kFadeStatesRegister = kTextureRegisters - 8;
	inline constexpr std::uint32_t kFadeRootsRegister = kTextureRegisters - 9;
	/** @brief The fade roots' seeds: a root's state until FadeStateCS first updates its generation. */
	inline constexpr std::uint32_t kFadeSeedsRegister = kTextureRegisters - 11;
	/** @brief The frame's per-object pixel rows, from PixelRowsCS. */
	inline constexpr std::uint32_t kPixelObjectsRegister = kTextureRegisters - 12;
	/** @brief The lowest register a vertex stage reads: Tree Wind's object LOD wind buffer (Features/TreeWind/TreeLodWind.h). */
	inline constexpr std::uint32_t kVertexTextureFirst = 99;

	/** @brief A buffer that device addresses point into. Stages turn it into a ref with DCLFRefFromBacking. */
	struct RecordBacking
	{
		RenderGraph::BufferRef ref;
		std::uint64_t address = 0;
		std::uint32_t bytes = 0;
		std::uint32_t pad[3]{};
	};
	static_assert(sizeof(RecordBacking) == 32);
	/** @brief Must match kDCLFBacking* in Common/DCLFFrameRecord.hlsli. */
	enum RecordBackingIndex : std::uint32_t
	{
		kBackingFrameConstants,
		kBackingPipelineRows,
		kBackingMaterialRows,
		kBackingAnimatedRows,
		kBackingShadowRows,
		kRecordBackings
	};

	struct DrawBindings
	{
		std::uint64_t vertexConstants[kConstantBufferRegisters];  // device addresses
		std::uint64_t pixelConstants[kConstantBufferRegisters];
		std::uint32_t textures[kTextureRegisters];  // descriptor heap indices
		std::uint32_t samplers[kSamplerRegisters];  // descriptor heap indices
		std::uint32_t frameBlocks[kFrameBlocks];    // uniform buffer heap indices of face 0's table
		RecordBacking backings[kRecordBackings];
	};
	static_assert(offsetof(DrawBindings, vertexConstants) == 0 && offsetof(DrawBindings, pixelConstants) == 112 && offsetof(DrawBindings, textures) == 224 &&
				  offsetof(DrawBindings, samplers) == 736 && offsetof(DrawBindings, backings) == 864 && sizeof(DrawBindings) == 864 + 32 * kRecordBackings);
	static_assert(sizeof(DrawBindings) % 256 == 0, "a uniform buffer view of a face's record starts and ends on 256 bytes");

	struct RegisterUsage
	{
		std::uint32_t vertexConstants = 0;  // bit per register
		std::uint32_t pixelConstants = 0;
		std::array<std::uint64_t, kTextureRegisters / 64> textures{};
		std::uint32_t samplers = 0;
	};

	struct Lookups;

	/** @brief The main colour pass with depth EQUAL, and the Z-prepass with depth LESS and writes. */
	inline constexpr std::uint32_t kColorVariant = 0;
	inline constexpr std::uint32_t kDepthVariant = 1;
	inline constexpr std::uint32_t kVariantCount = 2;

	/** @brief What a pipeline's modules read. A build makes one, which never changes, so its address tells whether two are the same. */
	struct PipelineReflection
	{
		std::array<RegisterUsage, kVariantCount> usage{};
		// Per Lighting variable, its float offset in its block. 0 means absent, except for a group's first variable.
		std::vector<std::uint8_t> vsTable, psTable;
	};

	/** @brief The refraction draw's Utility technique. The pulled build reads the engine's other options per draw. */
	inline constexpr std::uint32_t kRefractionTechnique = 0x20Au;

	/** @brief Depth is the DSV format, not typeless. */
	struct ForwardTargets
	{
		DXGI_FORMAT colour = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
		// For first-person motion vectors (AE 107129 slot 1), else unknown.
		DXGI_FORMAT colour2 = DXGI_FORMAT_UNKNOWN;

		bool operator==(const ForwardTargets&) const = default;
	};

	/** @brief Culls front faces unless two-sided, as the engine does for cube faces, whose projection mirrors the image. */
	struct ForwardPipelineKey
	{
		// Core's bits. A view's own bits sit above them.
		static constexpr std::uint32_t kForwardTwoSided = 1, kForwardTreeLod = 2, kForwardLines = 1u << 31;
		std::uint32_t vertexDescriptor = 0, pixelDescriptor = 0;
		std::uint32_t flags = 0;
		// As in a main PipelineKey. The pulled pixel stage is compiled for them.
		std::uint32_t runtimeVertex = 0, runtimePixel = 0;

		bool operator==(const ForwardPipelineKey&) const = default;
	};
	static_assert(std::has_unique_object_representations_v<ForwardPipelineKey>);
	static_assert(DrawFamilyLaneSlotOf(Api::DrawFamily::TreeInstances).forwardFlags == ForwardPipelineKey::kForwardTreeLod,
		"the TreeInstances family's lane slot is not ForwardPipelineKey::kForwardTreeLod");
	static_assert(DrawFamilyLaneSlotOf(Api::DrawFamily::Grass).forwardFlags == 0, "the Grass family has no faces, so no forward key flags");
	using ForwardPipelineKeyHash = BytesHash<ForwardPipelineKey>;

	struct TargetFormats
	{
		std::array<DXGI_FORMAT, 8> colors{};
		std::uint32_t colorCount = 0;
		DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;

		bool operator==(const TargetFormats&) const = default;
	};

	/** @brief The pipeline lane's results, immutable. A set index appears only once a published set version holds its pipeline. */
	struct PipelineCatalog
	{
		static constexpr std::uint32_t kNone = ~0u;
		struct Entry
		{
			std::uint32_t setIndex = kNone;  // kNone while pending, and for good once failed
			bool failed = false;
			std::shared_ptr<const PipelineReflection> reflection;  // null while setIndex is kNone
		};
		ankerl::unordered_dense::map<PipelineKey, Entry, PipelineKeyHash> entries;
		std::uint64_t revision = 0;
		std::shared_ptr<const void> setVersion;  // holds every setIndex above

		struct ShadowEntry
		{
			std::uint32_t setIndex = kNone;
			bool failed = false;
		};
		ankerl::unordered_dense::map<ShadowPipelineKey, ShadowEntry, ShadowPipelineKeyHash> shadowEntries;
		DXGI_FORMAT shadowFormat = DXGI_FORMAT_UNKNOWN, occlusionFormat = DXGI_FORMAT_UNKNOWN;
		std::shared_ptr<const void> shadowSetVersion;

		struct FamilyEntry
		{
			std::shared_ptr<const void> pipelines;
			bool failed = false;
		};
		std::array<FamilyEntry, kDrawFamilyLanes> families{};
		struct RefractionEntry
		{
			std::shared_ptr<const void> pipeline;
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
			bool failed = false;
		};
		RefractionEntry refraction, refractionLines;
		const RefractionEntry& RefractionOf(std::uint32_t a_rasterFlags) const { return RasterRefractionLines(a_rasterFlags) ? refractionLines : refraction; }
		struct ForwardEntry
		{
			std::shared_ptr<const void> pipeline;  // an rhi::PipelinePtr
			bool program = false;
			bool failed = false;  // for good
		};
		ankerl::unordered_dense::map<ForwardPipelineKey, ForwardEntry, ForwardPipelineKeyHash> forwardEntries;
		std::array<ForwardTargets, Api::kMaxViewSets> viewTargets{};

		const Entry* Find(const PipelineKey& a_key) const
		{
			const auto it = entries.find(a_key);
			return it == entries.end() ? nullptr : &it->second;
		}
		const ShadowEntry* FindShadow(const ShadowPipelineKey& a_key) const
		{
			const auto it = shadowEntries.find(a_key);
			return it == shadowEntries.end() ? nullptr : &it->second;
		}
		const ForwardEntry* FindForward(const ForwardPipelineKey& a_key) const
		{
			const auto it = forwardEntries.find(a_key);
			return it == forwardEntries.end() ? nullptr : &it->second;
		}
	};

	/** @brief The main pipeline keys the scene uses, each with its pipeline slot. */
	struct UsedPipelineKeys
	{
		std::vector<std::pair<PipelineKey, std::uint32_t>> keys;
	};

	/** @brief A diagnostic's request for the driver's machine code of main pipelines. Each is built again on the build pool. */
	struct PipelineCodeRequest
	{
		struct Code
		{
			std::string name;             // as in pipelines.csv
			std::vector<std::byte> data;  // the pipeline's own VkPipelineCache data
		};
		struct Item
		{
			PipelineKey key;
			std::vector<Code> codes;  // empty when the key has no build to repeat, or it failed
		};
		explicit PipelineCodeRequest(std::vector<Item> a_items) : items(std::move(a_items)), left(static_cast<std::uint32_t>(items.size())) {}
		/** @brief Any thread. Once true, the items are read only. */
		bool Done() const { return left.load(std::memory_order_acquire) == 0; }

		std::vector<Item> items;
		std::atomic<std::uint32_t> left;
	};

	/**
	 * @brief The graphics pipelines for DCLF's indirect draws, owned by the pipeline lane.
	 *
	 * The render thread only posts requests and inputs and reads its frame's catalog. A program that needs a register or attribute the
	 * layout cannot supply fails, and its objects are not drawn.
	 */
	class DrawPipelines
	{
	public:
		static constexpr std::uint32_t kNotReady = ~0u;
		static constexpr std::uint32_t kMaxPipelines = 4096;

		struct Stats
		{
			std::uint32_t requested = 0;
			std::uint32_t ready = 0;
			std::uint32_t failed = 0;
			std::uint32_t zPipelines = 0, zDepthOnly = 0;
			std::uint32_t shadowRequested = 0;
			std::uint32_t shadowReady = 0;
			std::uint32_t shadowFailed = 0;
			// Unfinished builds of every kind.
			std::uint32_t buildsInFlight = 0;
			// Finished builds, without the startup step's.
			std::uint32_t playBuildsFinished = 0;
			std::uint32_t setPublishes = 0, shadowSetPublishes = 0;
			std::uint32_t catalogs = 0, catalogsUnannounced = 0;  // published, and of them without a wake of the scene lane
			struct DrawFamilyCounters
			{
				const char* label = nullptr;
				std::uint32_t requested = 0, ready = 0, failed = 0, waits = 0;
			};
			std::array<DrawFamilyCounters, kDrawFamilyLanes> drawFamilies{};
			// Released: the last scene user left. Dropped: built with no scene user, to warm the caches. Recreated: built again after either.
			std::uint32_t resident = 0, released = 0, dropped = 0, recreated = 0;
			std::uint32_t keysReleasedThrice = 0, mostReleases = 0;
			// The scene's waits for keys during play, and how many took over one, two and four 60 Hz frames.
			std::uint32_t waits = 0, waitsOver1 = 0, waitsOver2 = 0, waitsOver4 = 0;
			double waitMeanMs = 0.0, waitLongestMs = 0.0;
			std::uint32_t forwardRequested = 0, forwardReady = 0, forwardFailed = 0;
			std::uint32_t forwardWaits = 0;
			struct Family
			{
				std::uint32_t requested = 0, ready = 0, failed = 0;
			};
			std::array<Family, Extensions::kProgramFamilies> families{};
		};

		static DrawPipelines& Get();

		bool Enabled() const;
		/** @brief Whether the device has the counted indirect draws the GPU path needs. Otherwise every cell is CPU-driven. */
		bool GpuDriven() const;

		/** @brief Render thread, once at setup. Other formats in a second call are fatal. a_taaMask: the forward pass's second target. */
		void InitTargetFormats(const TargetFormats& a_formats, DXGI_FORMAT a_taaMask);
		bool HasTargetFormats() const { return targets.colorCount != 0; }
		const TargetFormats& Targets() const { return targets; }

		/** @brief Scene lane, latest wins. A key's pipelines are built when a posted set first names it and kept only while one does. */
		void PostUsedKeys(std::unique_ptr<UsedPipelineKeys> a_keys);
		/** @brief Any thread. Builds a key ahead of its use, to warm the driver's caches. Dropped unless the scene uses the key by then. */
		void WarmLighting(const PipelineKey& a_key);
		/** @brief Any thread. Answered only for keys built while CS_INTEL_GPU_CAPTURE was on. */
		void RequestCode(std::shared_ptr<PipelineCodeRequest> a_request);
		/** @brief Scene lane. Null if there is none newer than the last call's. */
		std::shared_ptr<const PipelineCatalog> TakeCatalog();
		/** @brief Frame start. Holds the catalog the frame's publication was resolved from, for the game half or the render side. */
		void HoldCatalog(std::shared_ptr<const PipelineCatalog> a_catalog, bool a_gameHalf) { (a_gameHalf ? gameCatalog : heldCatalog) = std::move(a_catalog); }
		/** @brief Null before the first. */
		const std::shared_ptr<const PipelineCatalog>& HeldCatalog(bool a_gameHalf) const { return a_gameHalf ? gameCatalog : heldCatalog; }

		/** @brief Any thread. */
		void RequestShadow(const ShadowPipelineKey& a_viewKey, const ShadowPipelineKey& a_casterKey, std::uint32_t a_occlusion);
		/** @brief Render thread, once at setup. Other formats in a second call are fatal. */
		void InitShadowInputs(DXGI_FORMAT a_format, DXGI_FORMAT a_occlusionFormat, RE::BSShader& a_utility);

		/** @brief Render thread. An id for a rasterizer state and the depth format of a_renderMode's map, or 0 if a pipeline cannot express it. */
		std::uint32_t ShadowRasterStateId(const D3D11_RASTERIZER_DESC& a_desc, std::uint32_t a_renderMode);

		/** @brief Render thread. The id of the same state with pipelines that clip casters sunward of an Interior Sun window pane. 0 for an unknown id. */
		std::uint32_t ShadowWindowClipTwin(std::uint32_t a_state);

		/** @brief Render thread. The id for views that draw most casters without culling (Extensions::CasterCulling). It has no pipelines of its own:
		 *  the lookups choose a_state's one- or two-sided ones by caster (ShadowLookupInputs::twoSidedStates). 0 for an unknown id. */
		std::uint32_t ShadowTwoSidedTwin(std::uint32_t a_state);

		/** @brief The registered ids are 1 to this. */
		std::uint32_t ShadowRasterStateCount() const;

		/** @brief Render thread. Asks for a draw family's Z-prepass and colour pipelines. */
		void RequestFamily(Api::DrawFamily a_family);
		/** @brief Render thread. The engine shader a draw family's programs come from. */
		void SetFamilyInputs(Api::DrawFamily a_family, RE::BSShader& a_shader);
		/** @brief Render thread. The pipeline follows once SetRefractionInputs has posted. */
		void RequestRefraction();
		/** @brief Render thread. */
		void SetRefractionInputs(RE::BSShader& a_utility, DXGI_FORMAT a_format, std::uint8_t a_writeMask);
		/** @brief Render thread. Repeats are dropped. */
		void RequestForward(const ForwardPipelineKey& a_key);
		/** @brief Render thread. A change rebuilds every forward pipeline. */
		void SetViewForwardTargets(Api::ViewSetId a_view, const ForwardTargets& a_targets);
		/** @brief Render thread. */
		void NoteFamilyWait(Api::DrawFamily a_family, bool a_waited) { stats.drawFamilies[static_cast<std::size_t>(a_family)].waits += a_waited ? 1u : 0u; }
		/** @brief Render thread. */
		void NoteForwardWait(bool a_waited) { stats.forwardWaits += a_waited ? 1u : 0u; }

		/** @brief Render thread, inside the deferred pass: CS swaps in its deferred blend states only between StartDeferred and ResetBlendStates. */
		void CaptureEngineStates();

		DXGI_FORMAT ShadowFormat() const;

		/** @brief Any thread. */
		Stats GetStats() const;

		struct PrecompileProgress
		{
			bool pending = false;
			std::uint32_t total = 0;
			std::uint32_t finished = 0;  // built, failed or left for play
			std::uint32_t failed = 0;
			// Stages are being read or compiled, and no pipeline has finished yet.
			bool preparing = false;
			std::uint32_t stages = 0;
			std::uint32_t stagesFinished = 0;
		};
		/**
		 * @brief Any thread, when a batch of CS's startup compile ends. Requests the shader stages of the listed pipelines on a background
		 * job, so StartPrecompile finds them ready. The startup compile cannot ask for all of them: a pulled pixel stage depends on its
		 * pipeline's runtime descriptors, which only the lists know. Does nothing before the engine has loaded its shaders.
		 */
		void PrepareStages();
		/** @brief Main thread, at kDataLoaded. Queues the listed keys (PipelineKeySource.h) as background builds. Off with CS_DCLF_PIPELINE_PRECOMPILE=0. */
		void StartPrecompile();
		/** @brief Any thread. */
		PrecompileProgress GetPrecompileProgress() const;
		/** @brief Any thread. The unfinished startup keys a load waits for: the listed ones, not the expander's guesses. 0 after the skip key. */
		std::uint32_t PrecompileKeysHoldingLoads() const;

	private:
		DrawPipelines();
		~DrawPipelines();

		struct Impl;
		std::unique_ptr<Impl> impl;
		TargetFormats targets;
		std::shared_ptr<const PipelineCatalog> heldCatalog;
		std::shared_ptr<const PipelineCatalog> gameCatalog;
		Stats stats;

		friend struct IndirectState GetIndirectState(const PipelineCatalog&);
		friend std::vector<std::uint32_t> ZGroupsOf(const PipelineCatalog&);
		friend bool IndirectStateValid(const PipelineCatalog&);
		friend bool ZGroupPipelineReady(const PipelineCatalog&, std::uint32_t);
		friend struct ForwardPipelineAccess;
		friend struct PicturePipelineAccess;
		friend struct DirectDrawLayouts GetDirectDrawLayouts();
		friend struct ShadowIndirectState GetShadowIndirectState(const PipelineCatalog&, DXGI_FORMAT);
	};

	bool InNativeGameHalf();

	/** @brief The asking half's catalog of the frame. */
	inline const PipelineCatalog* FrameCatalog()
	{
		return DrawPipelines::Get().HeldCatalog(InNativeGameHalf()).get();
	}
}
