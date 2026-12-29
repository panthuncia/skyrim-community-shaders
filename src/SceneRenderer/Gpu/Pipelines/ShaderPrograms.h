#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "SceneRenderer/Extensions/ProgramFamilies.h"
#include "SceneRenderer/Gpu/Pipelines/DrawFamilyLaneSlots.h"
#include "SceneRenderer/Scene/Model/Records.h"

namespace SceneRenderer
{
	static_assert(ProgramFamilySlotOf(Api::ProgramFamily::Effect).keyBit == kRasterEffect &&
					  ProgramFamilySlotOf(Api::ProgramFamily::Effect).spareShift == kRasterLightingSpareShift,
		"the Effect family's slot is not Records.h's kRasterEffect and kRasterLightingSpareShift");
	static_assert(ProgramFamilySlotOf(Api::ProgramFamily::Water).keyBit == kRasterWater, "the Water family's slot is not Records.h's kRasterWater");
	static_assert(ProgramFamilySlotOf(Api::ProgramFamily::ParticleShader).keyBit == kRasterParticleShader,
		"the particle shader family's slot is not Records.h's kRasterParticleShader");
	/** @brief DXC's -fvk-{b,t,s,u}-shift, so the layout maps each register class on its own. */
	inline constexpr std::uint32_t kBindingShiftB = 0;
	inline constexpr std::uint32_t kBindingShiftT = 200;
	inline constexpr std::uint32_t kBindingShiftS = 400;
	inline constexpr std::uint32_t kBindingShiftU = 500;

	/** @brief Which runtime descriptors a pulled stage takes as literals. */
	inline constexpr std::uint8_t kLiteralVertex = 1, kLiteralPixel = 2, kLiteralBoth = kLiteralVertex | kLiteralPixel;

	enum class FoliageStage : std::uint8_t
	{
		None,
		Id,     // the Z-prepass's alpha-tested pair, which also writes the pixel's ID
		Pose,   // compute: the vertex stage for the vertices of a draw
		Light,  // compute: the colour pixel stage for the pixels of the IDs
	};

	struct ShaderStageSpec
	{
		bool pixel = false;
		std::uint32_t descriptor = 0;
		bool depth = false;
		bool pulled = false;
		// The runtime descriptors a pulled stage is compiled for, so the compiler folds the permutation branches. Only those in literals count.
		std::uint8_t literals = 0;
		std::uint32_t runtimeVertex = 0, runtimePixel = 0;
		// For the Z-prepass's alpha test (DCLF_DEPTH_TEX): the vertex stage passes the diffuse texture's and sampler's heap indices as a
		// flat attribute, so the sample does not wait on the material row's loads.
		bool depthTex = false;
		// DCLF_LATE_DEPTH: the pipeline writes depth, which must not happen for a discarded fragment. Other colour builds test depth
		// before shading ([earlydepthstencil]).
		bool lateDepth = false;
		// A depthTex build that carries only what the alpha test reads (DCLF_DEPTH_ALPHA, LightingDepthAlpha). It changes both stages' interface.
		bool depthAlpha = false;
		// The index plus one of the view set whose define the stage has (ViewKeyRule::pixelDefine), or 0.
		std::uint8_t pixelView = 0;
		FoliageStage foliage = FoliageStage::None;
	};

	/** @brief A key's lookup descriptors, and the runtime ones its pulled stages are compiled for. */
	struct ProgramDescriptors
	{
		std::uint32_t vertex = 0, pixel = 0;
		std::uint32_t runtimeVertex = 0, runtimePixel = 0;
		// Bits of ShaderStageSpec, as words so the hash covers no padding.
		std::uint32_t lateDepth = 0;
		std::uint32_t pixelView = 0;

		bool operator==(const ProgramDescriptors&) const = default;
	};
	static_assert(std::has_unique_object_representations_v<ProgramDescriptors>);
	using ProgramDescriptorsHash = BytesHash<ProgramDescriptors>;

	class StageModule;

	/**
	 * @brief A compiled stage's binary (SPIR-V or DXIL), as programs hold it: its size and where its bytes are. Most stages wait long for
	 * a pipeline or never get one, so the bytes stay in the shader store until a build reads them.
	 *
	 * A build makes its own copy of its program with ForBuild. The bytes of a stage are read when that copy first asks, and freed with
	 * the last copy that has them.
	 */
	class StageBinary
	{
	public:
		StageBinary() = default;
		explicit StageBinary(std::shared_ptr<const StageModule> a_module) :
			module(std::move(a_module)) {}

		std::size_t size() const;
		bool empty() const { return size() == 0; }
		/** @brief The stage itself, the same for every copy. */
		const StageModule* Module() const { return module.get(); }

		/** @brief A copy that can give the bytes. One thread's, and not the render thread's: the first use reads a file. */
		StageBinary ForBuild() const;
		/** @brief A copy that holds no bytes. */
		StageBinary WithoutBytes() const { return StageBinary(module); }
		/** @brief The bytes, valid while this copy lives. Only a ForBuild copy has them. Throws when they can't be read. */
		std::span<const std::byte> Bytes() const;
		operator std::span<const std::byte>() const { return Bytes(); }
		const std::byte* data() const { return Bytes().data(); }

	private:
		std::shared_ptr<const StageModule> module;
		bool forBuild = false;
		mutable std::shared_ptr<const std::vector<std::byte>> bytes;
	};

	/** @brief A build's own copy of a program, whose stages give their bytes (StageBinary::ForBuild). */
	template <class P>
	P ProgramForBuild(const P& a_program)
	{
		P copy = a_program;
		copy.ForEachStage([](StageBinary& a_stage) { a_stage = a_stage.ForBuild(); });
		return copy;
	}

	/** @brief Whether a program can never be made from the current sources, and what the compiler said. */
	struct ProgramFailure
	{
		bool failed = false;
		std::string compile;  // the compiler's messages, empty when nothing was compiled
	};

	/** @brief Not a Utility descriptor's bit: builds with INTERIOR_WINDOW_CASTER (Interior Sun's caster clip). Never in a key slot's technique. */
	inline constexpr std::uint32_t kShadowWindowCasterTechnique = 1u << 31;

	/**
	 * @brief The SPIR-V or DXIL programs of the shader permutations DCLF draws.
	 *
	 * Each stage is compiled once, asynchronously, and cached on disk by content. Completions wake the pipeline lane, which owns the
	 * program entries. When a shader reload moves the sources generation, the lane drops them all.
	 */
	class ShaderPrograms
	{
	public:
		struct Program
		{
			StageBinary vertex;
			StageBinary pixel;
			StageBinary depthPixel;
			// The Z-prepass plain draws' stages.
			StageBinary pulledVertex;
			StageBinary pulledDepthPixel;
			// The plain colour draws'.
			StageBinary pulledPixel;
			// For a depth pipeline without a pixel stage. Empty for a program family.
			StageBinary pulledDepthVertex;
			// pulledVertex for an alpha-tested depth pipeline (DCLF_DEPTH_TEX). Empty for a program family.
			StageBinary pulledDepthTexVertex;
			// The foliage visibility path's, or empty.
			StageBinary foliageIdVertex, foliageIdPixel, foliagePose, foliageLight;
			void ForEachStage(auto&& a_visit)
			{
				for (auto* stage : { &vertex, &pixel, &depthPixel, &pulledVertex, &pulledDepthPixel, &pulledPixel, &pulledDepthVertex, &pulledDepthTexVertex, &foliageIdVertex,
						 &foliageIdPixel, &foliagePose, &foliageLight })
					a_visit(*stage);
			}
			// A key whose vertex layout lacks one fails.
			std::uint32_t vertexAttributes = 0;
			// The oldest stage's sources generation.
			std::uint64_t fingerprint = 0, sourcesGeneration = 0;
		};

		struct Stats
		{
			std::uint32_t requested = 0;
			std::uint32_t ready = 0;
			std::uint32_t failed = 0;
			std::uint32_t fromCache = 0;
			std::uint32_t shadowRequested = 0;
			std::uint32_t shadowReady = 0;
			std::uint32_t shadowFailed = 0;
			// Lighting programs' lookup pairs: how many, how many with several runtime pairs, and the most for one.
			std::uint32_t lookupPairs = 0, severalRuntime = 0, mostRuntime = 0;
		};

		static ShaderPrograms& Get();

		bool Enabled() const;

		/** @brief The stages a runtime request had to compile because no precompile had asked for them. */
		static constexpr std::uint8_t kOnDemandVertex = 1, kOnDemandPixel = 2, kOnDemandDepthPixel = 4, kOnDemandPulledVertex = 8,
									  kOnDemandPulledDepthPixel = 16, kOnDemandPulledPixel = 32, kOnDemandPulledDepthVertex = 64,
									  kOnDemandPulledDepthTexVertex = 128;
		static std::string OnDemandStages(std::uint8_t a_stages);

		/** @brief The pipeline lane. Requests the program on the first call. Null until it is made. */
		std::shared_ptr<const Program> Find(const PipelineKey& a_key, RE::BSShader& a_lighting, std::uint8_t* a_onDemand = nullptr, ProgramFailure* a_failed = nullptr);
		/** @brief Whether the colour build can discard: Lighting.hlsl does so only under DO_ALPHA_TEST and SPARKLE. */
		static constexpr bool LightingPixelDiscards(std::uint32_t a_pixel)
		{
			constexpr std::uint32_t kDoAlphaTest = 1u << 20, kTechniqueShift = 24, kTechniqueMask = 0x3F, kMultiIndexSparkle = 14;
			return (a_pixel & kDoAlphaTest) || ((a_pixel >> kTechniqueShift) & kTechniqueMask) == kMultiIndexSparkle;
		}
		/**
		 * @brief Whether the pixel's alpha is the diffuse texture's at the mesh's own coordinates, so no parallax, projection or land layers.
		 * Decided here for both stages, because the vertex descriptor drops some techniques (State::ModifyShaderLookup).
		 */
		static constexpr bool LightingDepthAlpha(std::uint32_t a_pixel)
		{
			constexpr std::uint32_t kWorldMap = 1u << 18, kTechniqueShift = 24, kTechniqueMask = 0x3F;
			// Envmap, MTLand, LODLand, MultilayerParallax, MultiIndexSparkle, Eye, LODLandNoise, MTLandLODBlend
			constexpr std::uint32_t kOthers = 1u << 1 | 1u << 8 | 1u << 9 | 1u << 11 | 1u << 14 | 1u << 16 | 1u << 18 | 1u << 19;
			const std::uint32_t technique = (a_pixel >> kTechniqueShift) & kTechniqueMask;
			return !(a_pixel & kWorldMap) && technique < 32 && !(kOthers & (1u << technique));
		}
		/** @brief Whether the colour pipeline may write depth (DrawPipelines::Impl::Build) and may drop fragments, by discard or alpha to coverage. */
		static constexpr bool LateDepthOf(const PipelineKey& a_key)
		{
			const std::uint32_t flags = a_key.rasterFlags;
			const bool writesDepth = RasterDecalGroup(flags) == 3 || RasterTerrainGroup(flags) == 1 || (RasterForward(flags) && (flags & kRasterForwardDepthWrite));
			return writesDepth && (LightingPixelDiscards(a_key.pixelDescriptor) || (flags & kRasterAlphaToCoverage));
		}
		static ProgramDescriptors ProgramDescriptorsOf(const PipelineKey& a_key)
		{
			return { a_key.vertexDescriptor, a_key.pixelDescriptor, a_key.runtimeVertex, a_key.runtimePixel, LateDepthOf(a_key) ? 1u : 0u };
		}
		/** @brief The pipeline lane. Below every family's program id bit. */
		std::uint64_t LightingProgramId(const PipelineKey& a_key) { return ProgramId(ProgramDescriptorsOf(a_key)); }
		/** @brief In Program's member order. Without foliage stages the last four repeat the first. */
		static constexpr std::size_t kLightingStages = 12;
		static std::array<ShaderStageSpec, kLightingStages> LightingStages(const PipelineKey& a_key);

		/** @brief One Utility technique for the shadow views. Per-object values come from the record table, since a pipeline draws every object. */
		struct ShadowProgram
		{
			StageBinary vertex;
			StageBinary pixel;
			std::uint64_t fingerprint = 0, sourcesGeneration = 0;

			void ForEachStage(auto&& a_visit)
			{
				a_visit(vertex);
				a_visit(pixel);
			}
		};
		/** @brief The pipeline lane. Null while they build. */
		std::shared_ptr<const ShadowProgram> FindShadow(std::uint32_t a_technique, RE::BSShader& a_utility,
			std::uint8_t* a_onDemand = nullptr, ProgramFailure* a_failed = nullptr);

		struct DrawProgram
		{
			StageBinary vertex, pixel;            // colour
			StageBinary depthVertex, depthPixel;  // depth
			StageBinary vertex2, pixel2;          // empty with one colour program
			std::uint64_t fingerprint = 0, sourcesGeneration = 0;

			void ForEachStage(auto&& a_visit)
			{
				for (auto* stage : { &vertex, &pixel, &depthVertex, &depthPixel, &vertex2, &pixel2 })
					a_visit(*stage);
			}
		};
		std::shared_ptr<const DrawProgram> FindDrawFamily(Api::DrawFamily a_family, RE::BSShader& a_shader, ProgramFailure* a_failed = nullptr);

		/** @brief Forward passes draw colour and depth together, with pulled stages. */
		struct ForwardProgram
		{
			StageBinary vertex, pixel;
			std::uint64_t fingerprint = 0, sourcesGeneration = 0;

			void ForEachStage(auto&& a_visit)
			{
				a_visit(vertex);
				a_visit(pixel);
			}
		};
		/** @brief The pipeline lane. Null until both stages are compiled. */
		std::shared_ptr<const ForwardProgram> FindForward(const ProgramDescriptors& a_descriptors, RE::BSShader& a_lighting, ProgramFailure* a_failed = nullptr);
		/** @brief The pipeline lane. Below every draw family's forward program id. */
		std::uint64_t ForwardProgramId(const ProgramDescriptors& a_descriptors) { return ProgramId(a_descriptors); }
		/** @brief The pipeline lane. Only vertex and pixel stages, since forward objects have no Z-prepass. Null until both are compiled. */
		std::shared_ptr<const Program> FindFamily(Api::ProgramFamily a_family, const PipelineKey& a_key, const RE::BSShader& a_shader, ProgramFailure* a_failed = nullptr);
		/** @brief The pipeline lane. Distinct from every LightingProgramId. */
		std::uint64_t FamilyProgramId(Api::ProgramFamily a_family, const PipelineKey& a_key) { return LightingProgramId(a_key) | ProgramFamilySlotOf(a_family).programIdBit; }
		std::shared_ptr<const ForwardProgram> FindDrawFamilyForward(Api::DrawFamily a_family, RE::BSShader& a_shader, ProgramFailure* a_failed = nullptr);

		/** @brief The programs one UpdateLane made or failed. */
		struct Finished
		{
			std::vector<std::uint64_t> lighting;
			std::vector<std::uint32_t> shadow;
			std::vector<std::uint64_t> forward;
			std::array<std::vector<std::uint64_t>, Extensions::kProgramFamilies> families;
			std::array<bool, kDrawFamilyLanes> drawFamily{}, drawFamilyForward{};

			bool Empty() const
			{
				for (const auto& ids : families)
					if (!ids.empty())
						return false;
				for (std::size_t f = 0; f < kDrawFamilyLanes; ++f)
					if (drawFamily[f] || drawFamilyForward[f])
						return false;
				return lighting.empty() && shadow.empty() && forward.empty();
			}
			void Clear()
			{
				lighting.clear();
				shadow.clear();
				forward.clear();
				for (auto& ids : families)
					ids.clear();
				drawFamily.fill(false);
				drawFamilyForward.fill(false);
			}
		};
		/** @brief The pipeline lane. Takes the finished compiles. */
		void UpdateLane(Finished& a_finished);

		/** @brief The pipeline lane, before UpdateLane. Drops every entry and returns true when a shader reload moved the sources. */
		bool FollowSources();

		/** @brief Any thread. */
		static std::uint64_t CurrentSourcesGeneration();
		static std::string SourcePathOf(const RE::BSShader& a_shader);

		/**
		 * @brief The callback of the Rebuild functions, which compile a program from the current files on any thread without blocking.
		 * It runs once with the program, or null and why. Once superseded is set, queued compiles do not run and it may get null.
		 */
		template <class P>
		struct Rebuilt
		{
			std::function<void(std::shared_ptr<const P>, std::string)> done;
			std::shared_ptr<const std::atomic<bool>> superseded;

			void operator()(std::shared_ptr<const P> a_program, std::string a_error) const { done(std::move(a_program), std::move(a_error)); }
		};
		void RebuildLighting(const PipelineKey& a_key, const RE::BSShader& a_lighting, Rebuilt<Program> a_done);
		void RebuildFamily(Api::ProgramFamily a_family, const PipelineKey& a_key, const RE::BSShader& a_shader, Rebuilt<Program> a_done);
		void RebuildShadow(std::uint32_t a_technique, const RE::BSShader& a_utility, Rebuilt<ShadowProgram> a_done);
		void RebuildDrawFamily(Api::DrawFamily a_family, const RE::BSShader& a_shader, Rebuilt<DrawProgram> a_done);
		void RebuildForward(const ProgramDescriptors& a_descriptors, const RE::BSShader& a_lighting, Rebuilt<ForwardProgram> a_done);
		void RebuildDrawFamilyForward(Api::DrawFamily a_family, const RE::BSShader& a_shader, Rebuilt<ForwardProgram> a_done);

		// Called by CS's compile workers. Requests before ORG is initialised wait for StartPrecompile.
		struct Precompiled
		{
			bool built = true;       // no stage it waited for failed
			bool fromStore = false;  // every such stage came from the shader store
		};
		Precompiled Precompile(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor);
		/** @brief Any thread. Whether a_shader's type is Lighting, Utility or a deferred range family's. */
		static bool Precompiles(const RE::BSShader& a_shader);
		/** @brief Any thread. The engine shader last handed over for a family whose shader has no known global. Null before the first. */
		static const RE::BSShader* FamilyShader(Api::ProgramFamily a_family);
		/** @brief Any thread. The engine's shader load calls it for every shader, so a family need not wait for a compile task that a warm cache never makes. */
		static void NoteFamilyShader(const RE::BSShader& a_shader);
		/** @brief Any thread. Null before NoteFamilyShader had it. */
		static const RE::BSShader* LoadedLightingShader();
		/** @brief Any thread. */
		bool CanPrepareStages();
		/** @brief Any thread. Requests the stages Find or FindFamily will ask for. a_family is Count for a Lighting key. */
		void PrepareStages(const PipelineKey& a_key, Api::ProgramFamily a_family, const RE::BSShader& a_shader);
		/** @brief Since the start. */
		struct StageCounts
		{
			std::uint32_t requested = 0, finished = 0;
		};
		/** @brief Any thread. */
		static StageCounts CountStages();
		void StartPrecompile();
		/** @brief Any thread. Precompile as a CS compile job, for a descriptor CS has no task of its own for (background compilation, or no disk cache). */
		void QueuePrecompile(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor);
		/** @brief Any thread. Compiles every technique of the shadow, occlusion and refraction pipelines as CS compile jobs, so the startup gate waits. */
		void PrecompileDerivedStages(const RE::BSShader& a_utility);

		/** @brief Any thread. */
		Stats GetStats() const
		{
			Stats result;
			result.requested = laneStats.requested.load(std::memory_order_relaxed);
			result.ready = laneStats.ready.load(std::memory_order_relaxed);
			result.failed = laneStats.failed.load(std::memory_order_relaxed);
			result.fromCache = laneStats.fromCache.load(std::memory_order_relaxed);
			result.shadowRequested = laneStats.shadowRequested.load(std::memory_order_relaxed);
			result.shadowReady = laneStats.shadowReady.load(std::memory_order_relaxed);
			result.shadowFailed = laneStats.shadowFailed.load(std::memory_order_relaxed);
			result.lookupPairs = laneStats.lookupPairs.load(std::memory_order_relaxed);
			result.severalRuntime = laneStats.severalRuntime.load(std::memory_order_relaxed);
			result.mostRuntime = laneStats.mostRuntime.load(std::memory_order_relaxed);
			return result;
		}

	private:
		ShaderPrograms();
		~ShaderPrograms();

		template <class P, std::size_t N>
		struct ProgramEntry;
		using Entry = ProgramEntry<Program, kLightingStages>;
		using ShadowEntry = ProgramEntry<ShadowProgram, 2>;
		// The depth pair comes before the second colour pair, which repeats the first when there is one colour program.
		using DrawFamilyEntry = ProgramEntry<DrawProgram, 6>;
		using ForwardEntry = ProgramEntry<ForwardProgram, 2>;
		// Vertex and pixel, then the pulled pair. The depth slots repeat the pixel stages and are unread.
		using FamilyEntry = ProgramEntry<Program, 6>;
		struct StageCache;
		std::unique_ptr<StageCache> stages;
		/** @brief The shader files of one sources generation. Immutable. */
		struct Sources;
		std::shared_ptr<const Sources> sources;  // guarded by StageCache::requestMutex
		/** @brief Rereads the sources if the generation moved. */
		std::shared_ptr<const Sources> SourcesLocked();
		/** @brief Any thread. */
		std::shared_ptr<const Sources> CurrentSources();
		/** @brief A compile job. Waits for the stages and logs the summary. */
		void RunDerivedStages(const RE::BSShader& a_utility);
		/** @brief Any thread. */
		void DetachDerivedStages(const RE::BSShader& a_utility);
		/** @brief Any thread. */
		template <class P, std::size_t N>
		void CompileProgram(const RE::BSShader& a_shader, const std::array<ShaderStageSpec, N>& a_stages, Rebuilt<P> a_done);
		/** @brief The pipeline lane. */
		template <class E, class MakeStages>
		E& MakeEntry(std::unique_ptr<E>& a_slot, std::uint8_t a_user, std::uint64_t a_id, std::atomic<std::uint32_t>* a_requested, std::atomic<std::uint32_t>& a_failed,
			MakeStages&& a_makeStages);
		/** @brief The pipeline lane. Completes an entry whose stages are all done, or fails it at the first failed one. */
		template <class E, class Describe>
		void FinishEntry(E& a_entry, std::atomic<std::uint32_t>* a_ready, std::atomic<std::uint32_t>& a_failed, Describe&& a_describe);
		void FinishDrawFamily(std::uint8_t a_user, Finished& a_finished);

		/** @brief The pipeline lane. A small id per descriptors, kept for the process. */
		std::uint64_t ProgramId(const ProgramDescriptors& a_descriptors);
		const ProgramDescriptors& DescriptorsOfId(std::uint64_t a_id) const { return programDescriptors[static_cast<std::uint32_t>(a_id)]; }
		/** @brief The pipeline lane. Counts a new program's runtime pair against its lookup pair. */
		void NoteRuntimePair(const ProgramDescriptors& a_descriptors);
		ankerl::unordered_dense::map<ProgramDescriptors, std::uint32_t, ProgramDescriptorsHash> programIds;
		std::vector<ProgramDescriptors> programDescriptors;                       // by id
		ankerl::unordered_dense::map<std::uint64_t, std::uint32_t> runtimePairs;  // Lighting programs per lookup pair

		ankerl::unordered_dense::map<std::uint64_t, std::unique_ptr<Entry>> entries;
		ankerl::unordered_dense::map<std::uint32_t, std::unique_ptr<ShadowEntry>> shadowEntries;
		ankerl::unordered_dense::map<std::uint64_t, std::unique_ptr<ForwardEntry>> forwardEntries;
		std::array<std::unique_ptr<DrawFamilyEntry>, kDrawFamilyLanes> drawFamilyEntries;
		std::array<std::unique_ptr<ForwardEntry>, kDrawFamilyLanes> drawFamilyForwardEntries;
		std::array<ankerl::unordered_dense::map<std::uint64_t, std::unique_ptr<FamilyEntry>>, Extensions::kProgramFamilies> familyEntries;
		std::atomic<std::uint32_t> loggedFailures{ 0 };
		std::uint64_t entriesGeneration = 0;
		// Utility programs count apart.
		struct LaneStats
		{
			std::atomic<std::uint32_t> requested{ 0 }, ready{ 0 }, failed{ 0 }, fromCache{ 0 };
			std::atomic<std::uint32_t> shadowRequested{ 0 }, shadowReady{ 0 }, shadowFailed{ 0 };
			std::atomic<std::uint32_t> lookupPairs{ 0 }, severalRuntime{ 0 }, mostRuntime{ 0 };
		};
		LaneStats laneStats;
	};
}
