#pragma once

#include <ORGModuleServices/Async/GraphScheduler.h>
#include <atomic>
#include <deque>
#include <efsw/efsw.hpp>
#include <functional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

#include "Utils/WinApi.h"

using namespace std::chrono;

namespace ShaderConstants
{
	struct LightingPS
	{
		static const LightingPS& Get()
		{
			static LightingPS instance{};
			return instance;
		}

		const int32_t NumLightNumShadowLight = 0;
		const int32_t PointLightPosition = 1;
		const int32_t PointLightColor = 2;
		const int32_t DirLightDirection = 3;
		const int32_t DirLightColor = 4;
		const int32_t DirectionalAmbient = 5;
		const int32_t AmbientSpecularTintAndFresnelPower = 6;
		const int32_t MaterialData = 7;
		const int32_t EmitColor = 8;
		const int32_t AlphaTestRef = 9;
		const int32_t ShadowLightMaskSelect = 10;
		const int32_t VPOSOffset = 11;
		const int32_t ProjectedUVParams = 12;
		const int32_t ProjectedUVParams2 = 13;
		const int32_t ProjectedUVParams3 = 14;
		const int32_t SplitDistance = 15;
		const int32_t SSRParams = 16;
		const int32_t WorldMapOverlayParametersPS = 17;
		const int32_t AmbientColor = 18;
		const int32_t FogColor = 19;
		const int32_t ColourOutputClamp = 20;
		const int32_t EnvmapData = 21;
		const int32_t ParallaxOccData = 22;
		const int32_t TintColor = 23;
		const int32_t LODTexParams = 24;
		const int32_t SpecularColor = 25;
		const int32_t SparkleParams = 26;
		const int32_t MultiLayerParallaxData = 27;
		const int32_t LightingEffectParams = 28;
		const int32_t IBLParams = 29;
		const int32_t LandscapeTexture1to4IsSnow = 30;
		const int32_t LandscapeTexture5to6IsSnow = 31;
		const int32_t LandscapeTexture1to4IsSpecPower = 32;
		const int32_t LandscapeTexture5to6IsSpecPower = 33;
		const int32_t SnowRimLightParameters = 34;
		const int32_t CharacterLightParams = 35;
		const int32_t PBRFlags = 36;
		const int32_t PBRParams1 = 37;
		const int32_t LandscapeTexture2PBRParams = 38;
		const int32_t LandscapeTexture3PBRParams = 39;
		const int32_t LandscapeTexture4PBRParams = 40;
		const int32_t LandscapeTexture5PBRParams = 41;
		const int32_t LandscapeTexture6PBRParams = 42;
		const int32_t PBRParams2 = 43;
		const int32_t LandscapeTexture1GlintParameters = 44;
		const int32_t LandscapeTexture2GlintParameters = 45;
		const int32_t LandscapeTexture3GlintParameters = 46;
		const int32_t LandscapeTexture4GlintParameters = 47;
		const int32_t LandscapeTexture5GlintParameters = 48;
		const int32_t LandscapeTexture6GlintParameters = 49;

		const int32_t MaterialObjectRGBScale = 50;  // Projected material RGB scale in xyz, fuzz roughness in w

		const int32_t ShadowSampleParam = -1;
		const int32_t EndSplitDistances = -1;
		const int32_t StartSplitDistances = -1;
		const int32_t DephBiasParam = -1;
		const int32_t ShadowLightParam = -1;
		const int32_t ShadowMapProj = -1;
		const int32_t InvWorldMat = -1;
		const int32_t PreviousWorldMat = -1;
	};
}

namespace SIE
{
	enum class ShaderClass
	{
		Vertex,
		Pixel,
		Compute,
		Total,
	};

	class ShaderCompilationTask
	{
	public:
		enum Status
		{
			Pending,
			Failed,
			Completed
		};
		ShaderCompilationTask(ShaderClass shaderClass, const RE::BSShader& shader,
			uint32_t descriptor);
		/** @brief Builds the stages the graph draws the descriptor with, and records the result in the ShaderCache. */
		void Perform() const;

		/** @brief Returns a unique hash identifying this shader class, type, and descriptor combo. */
		size_t GetId() const;
		/** @brief Returns a human-readable string describing this task (shader file, class, defines). */
		std::string GetString() const;

		/**
		 * LPT scheduling score: higher = more expensive = should be dispatched first.
		 * Based on shader type, class, descriptor complexity, and known heavy defines.
		 * Computed once at construction and cached.
		 */
		/** Gets the cached LPT scheduling priority. */
		int GetPriority() const { return cachedPriority; }
		/** @brief Records the QPC timestamp when this task was enqueued. */
		void SetEnqueuedQpc(int64_t qpc) { enqueuedQpc = qpc; }
		/** @brief Gets the QPC timestamp when this task was enqueued. */
		int64_t GetEnqueuedQpc() const { return enqueuedQpc; }

		bool operator==(const ShaderCompilationTask& other) const;

	protected:
		ShaderClass shaderClass;
		const RE::BSShader& shader;
		uint32_t descriptor;

	private:
		static int ComputePriority(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor);
		int cachedPriority;
		int64_t enqueuedQpc = 0;
	};
}

template <>
struct std::hash<SIE::ShaderCompilationTask>
{
	std::size_t operator()(const SIE::ShaderCompilationTask& task) const noexcept
	{
		return task.GetId();
	}
};

struct TaskPriorityLess
{
	bool operator()(const SIE::ShaderCompilationTask& a, const SIE::ShaderCompilationTask& b) const
	{
		if (a.GetPriority() != b.GetPriority()) {
			return a.GetPriority() < b.GetPriority();
		}
		return a.GetId() < b.GetId();
	}
};

namespace SIE
{
	/**
	 * Threshold above which a shader task is considered "heavy" and benefits
	 * from P-core placement on hybrid CPUs. Used for thread-priority hints,
	 * telemetry, and developer-facing diagnostics.
	 */
	constexpr int kHeavyPriorityThreshold = 500;

	class ShaderCache;

	class CompilationSet
	{
		friend class ShaderCache;

	public:
		LARGE_INTEGER lastReset;
		LARGE_INTEGER lastCalculation;
		std::atomic<int64_t> completionTime;  // When compilation completed (QuadPart equivalent)
		LARGE_INTEGER frequency;
		LARGE_INTEGER totalTime = { 0 };

		CompilationSet()
		{
			QueryPerformanceFrequency(&frequency);
			QueryPerformanceCounter(&lastReset);
			QueryPerformanceCounter(&lastCalculation);
			completionTime.store(0, std::memory_order_relaxed);
		}

		/** @brief A compile job's work, taken when the job starts: a queued direct job, or else the
		 *  permutation-matrix task of the highest priority. None when nothing is queued. Under compilationMutex. */
		std::optional<std::variant<ShaderCompilationTask, std::function<void()>>> TakeNextLocked();
		/** @brief Under compilationMutex: how much is queued for compile jobs to take. */
		size_t QueuedWorkLocked() const { return directTasks.size() + availableTasks.size(); }
		/** @brief Queues a job the compile jobs take before the matrix (ShaderCache::RunCompileJob). */
		void EnqueueDirect(std::function<void()> work);
		/** @brief Enqueues a task for compilation. */
		void Add(const ShaderCompilationTask& task);
		/** @brief Marks a task as finished and records its timing metrics. */
		void Complete(const ShaderCompilationTask& task);
		/** @brief A compile job ended, or was dropped before it started (a_started false): frees its slot and dispatches what the
		 *  slot lets run. */
		void ReleaseDispatchSlot(bool a_started);
		/** @brief Resets all task queues and counters for a fresh compilation pass. */
		void Clear();
		/** @brief Formats a millisecond duration into a human-readable time string. */
		static std::string GetHumanTime(double a_totalMs);
		/** @brief Returns elapsed time alone or with the compilation statistics. */
		std::string GetStatsString(bool a_timeOnly = false);
		std::atomic<uint64_t> completedTasks = 0;
		std::atomic<uint64_t> totalTasks = 0;
		std::atomic<uint64_t> failedTasks = 0;
		std::atomic<uint32_t> dispatchedTasksInFlight = 0;  // compile jobs queued or running: at most the background arena's width
		uint32_t jobsNotStarted = 0;                        // of those, the ones queued; under compilationMutex
		std::atomic<uint64_t> diskHitTasks = 0;             // tasks resolved from disk cache rather than compiled
		std::atomic<uint64_t> slowTasks = 0;                // shaders taking >= 2s
		std::atomic<uint64_t> verySlowTasks = 0;            // shaders taking >= 8s
		std::atomic<uint32_t> heavyTasksInFlight = 0;       // number of dispatched heavy (>= kHeavyPriorityThreshold) tasks still running
		std::mutex compilationMutex;

		/** Per-task timing record stored for post-mortem analysis and developer UI. */
		struct SlowTaskRecord
		{
			std::string key;  // ShaderCompilationTask::GetString() — "fxpFile:Class:defines"
			double elapsedMs = 0.0;
			double queueWaitMs = 0.0;
			int priority = 0;               // estimated compile weight (see ComputePriority)
			int defineCount = 0;            // popcount of descriptor — active define permutations
			uintmax_t sourceSizeBytes = 0;  // HLSL source file size at compile time
		};

		/** On-demand parallelism metrics derived from task timings. */
		struct ParallelismStats
		{
			double workMs = 0.0;                  // W = sum of all task times
			double spanMs = 0.0;                  // S ~= longest single task
			double makespanMs = 0.0;              // T_p = wall-clock compile duration
			double avgParallelism = 0.0;          // W / S
			double infiniteCoreEfficiency = 0.0;  // S / T_p
			double infiniteCoreGapPercent = 0.0;  // 100 * (1 - S / T_p)
			double avgQueueWaitMs = 0.0;          // average enqueue -> dispatch delay
			double maxQueueWaitMs = 0.0;          // worst enqueue -> dispatch delay
			size_t sampleCount = 0;
		};

		/**
		 * All per-task timing records for this build (appended from multiple threads).
		 * Protected by slowTasksMutex.
		 */
		std::vector<SlowTaskRecord> slowTaskRecords;
		mutable std::mutex slowTasksMutex;

		/** @brief Returns a copy of the N records with the highest elapsedMs, sorted descending. */
		std::vector<SlowTaskRecord> GetTopSlowTasks(size_t n = 3) const;

		/** @brief Computes parallelism metrics on demand from collected task timings. */
		std::optional<ParallelismStats> GetParallelismStats() const;

	private:
		/** Tasks awaiting dispatch, ordered by cached priority and task id. */
		std::set<ShaderCompilationTask, TaskPriorityLess> availableTasks;
		std::set<ShaderCompilationTask, TaskPriorityLess> tasksInProgress;
		std::set<ShaderCompilationTask, TaskPriorityLess> processedTasks;  // completed or failed
		std::deque<std::function<void()>> directTasks;                     // see EnqueueDirect
	};

	struct ShaderCacheResult
	{
		ShaderCompilationTask::Status status;
		system_clock::time_point compileTime = system_clock::now();
		bool loadedFromDisk = false; /**< true when the stages were read from the disk cache rather than compiled */
	};

	namespace SShaderCache
	{
		/** @brief Extracts the technique field (bits 24-29) from a shader descriptor. */
		constexpr uint32_t GetTechnique(uint32_t a_descriptor)
		{
			return 0x3F & (a_descriptor >> 24);
		}
	}

	class UpdateListener;

	class ShaderCache
	{
	public:
		static ShaderCache& Instance()
		{
			static ShaderCache instance;
			return instance;
		}

		/** @brief Returns true if any shader compilation tasks are in progress. */
		bool IsCompiling();
		/**
		 * @brief Queues a compile job outside the permutation matrix (Drawcall Limit Fix's stage precompiles). Compile jobs take it
		 * before the matrix's tasks, within the same width. It counts toward IsCompiling until it returns. Any thread.
		 */
		void RunCompileJob(std::function<void()> a_job);
		/** Gets whether compiled shaders are dumped to disk as raw blobs. */
		bool IsDump() const;
		/** Sets whether compiled shaders are dumped to disk as raw blobs. */
		void SetDump(bool value);
		/** @brief Signals all compilation threads to stop and clears pending tasks. */
		void StopCompilation();

		/** Gets whether the persistent disk cache is enabled. */
		bool IsDiskCache() const;
		/** Sets whether the persistent disk cache is enabled. */
		void SetDiskCache(bool value);
		/** @brief Deletes the shader store and everything else in the on-disk cache folder, so every shader compiles again. */
		void DeleteDiskCache();
		/** @brief True after a user action cleared every shader, until the menu banner is dismissed. */
		bool IsRecachePending() const { return recachePending; }
		void SetRecachePending(bool value) { recachePending = value; }
		/** Gets whether the filesystem watcher for hot-reload is active. */
		bool UseFileWatcher() const;
		/** Sets whether the filesystem watcher for hot-reload is active. */
		void SetFileWatcher(bool value);

		/** @brief Starts the efsw filesystem watcher for shader hot-reload. */
		void StartFileWatcher();
		/** @brief Stops the filesystem watcher and releases its resources. */
		void StopFileWatcher();

		/**
		 * @brief Updates the shader modification time for the given shader type.
		 *
		 * This function checks if the shader's file modification time has changed or
		 * forces an update based on the a_forceUpdate flag. If the file does not exist,
		 * or the shader type is invalid, the update is skipped.
		 *
		 * @param a_type The shader type as a string (case insensitive).
		 * @param a_forceUpdate If true, forces an update regardless of the actual file modification time.
		 * @return true if the shader modification time was updated, false otherwise.
		 */
		bool UpdateShaderModifiedTime(const std::string& a_type, boolean a_forceUpdate = false);
		/**
		 * @brief Checks if the shader has been modified since the given time.
		 *
		 * This function compares the shader's last modification time against the provided
		 * time point to determine if it has been updated.
		 *
		 * @param a_type The shader type as a string (case insensitive).
		 * @param a_current The time point to compare against.
		 * @return true if the shader has been modified after the given time point, false otherwise.
		 */
		bool ShaderModifiedSince(const std::string& a_type, system_clock::time_point a_current);

		/** @brief Drops every shader and tells the features, whose ClearShaderCache changes state of the render side. Render owner. */
		void Clear();
		/** @brief Clear at the end of the frame, for other threads. Any thread. */
		void RequestClear() { clearRequested.store(true, std::memory_order_release); }
		/**
		 * @brief Changes what shaders compile with: stops the compile jobs, calls activate, then clears. Render owner. While jobs still
		 * run, that happens at the end of a later frame, and frames keep the old shaders until then. A call before it is done is
		 * ignored, so call it each frame until activate ran.
		 */
		void Reload(const std::function<void()>& activate);
		/** @brief Render owner, after each present: a requested clear, and a reload whose compile jobs have ended. */
		void ServiceFrameEnd();
		void Clear(RE::BSShader::Type a_type);
		/**
   		* @brief Clears and marks shaders for recompilation based on the given path.
 		*
 		* This function looks up the provided `a_path` in the `hlslToShaderMap`.
		* If the path exists in the map, it iterates through all the shader entries associated
		* with that path, clears the shaders, and marks them for recompilation by updating their
		* modified times, and logs the operation.
		*
		* @param a_path The file path associated with the shaders to be marked for recompilation.
		*
		* @returns bool whether a shader was found in the `hlslToShaderMap`
		*
		* @note The function assumes that `a_path` corresponds to shaders stored in `hlslToShaderMap`.
		* If the path is not found in the map, the function does nothing. Also, only files compiled
		* during session will be identified. Disk cached shaders will not be cleared and a further
		* cache clear may be necessary.
		*
		* @threadsafe The function locks the internal map (`mapMutex`) to ensure thread safety when
		* accessing or modifying shared shader map data.
		*/
		bool Clear(const std::string& a_path);

		/** @brief Records that the graph's stages for a descriptor were built, or failed to build, by its compile task. */
		void AddBuiltStages(ShaderClass a_class, const RE::BSShader& a_shader, uint32_t a_descriptor, bool a_built, bool a_fromStore);

		/** @brief Whether the key compiled successfully since its source last changed. */
		bool IsShaderCompleted(const std::string& a_key);
		bool IsShaderCompleted(const SIE::ShaderCompilationTask& a_task);
		bool IsShaderLoadedFromDisk(const std::string& a_key);
		ShaderCompilationTask::Status GetShaderStatus(const std::string& a_key);
		std::string GetShaderStatsString(bool a_timeOnly = false);

		/**
		 * @brief Queues the build of the stages the graph draws a descriptor with, as one counted compile task. Does nothing for a
		 * shader whose stages are built elsewhere (DrawcallLimitFix::HasShaderStages), and in background mode.
		 */
		void QueueStages(const RE::BSShader& a_shader, ShaderClass a_class, uint32_t a_descriptor);

		/// @brief Source files may have changed, so the next builds must read them again.
		///        A feature calls this before it recompiles its own shaders.
		void ReloadShaderSources();

		static std::string GetDefinesString(const RE::BSShader& shader, uint32_t descriptor);
		/** @brief Returns the engine and feature defines for compiling a matching shader technique. */
		static std::vector<std::pair<const char*, const char*>> GetTechniqueDefines(const RE::BSShader& shader, uint32_t descriptor);

		/**
		 * @brief The preprocessor defines a permutation is compiled with (without the developer-mode
		 * debug defines): the shader-class define, the global feature defines and the permutation's own.
		 */
		static std::vector<std::pair<std::string, std::string>> GetCompileDefines(const RE::BSShader& shader, ShaderClass shaderClass, uint32_t descriptor);

		/**
		 * @brief GetCompileDefines from the shader type alone, for a permutation described before the engine made its shader object.
		 * Not for ImageSpace, whose defines come from the object.
		 */
		static std::vector<std::pair<std::string, std::string>> GetCompileDefines(RE::BSShader::Type type, ShaderClass shaderClass, uint32_t descriptor);

		uint64_t GetCompletedTasks();
		uint64_t GetFailedTasks();
		/**
		 * @brief Count currently failed shader entries in the shader map.
		 *
		 * This inspects the `shaderMap` under lock and returns the number of
		 * entries whose status is `ShaderCompilationTask::Status::Failed`.
		 */
		uint64_t GetCurrentFailedCount();
		uint64_t GetTotalTasks();
		uint64_t GetDiskHitTasks();
		/** @brief Where the shader store lives and how much it holds. */
		struct ShaderStoreUsage
		{
			std::string path;  ///< Absolute, UTF-8
			uint64_t artifacts = 0;
			uint64_t bytes = 0;
			uint64_t maxBytes = 0;
		};
		/** @brief Measures the shader store on disk. This walks its folder, so call it away from the frame. */
		ShaderStoreUsage GetShaderStoreUsage();
		void ToggleErrorMessages();
		bool IsHideErrors();

		// Overlay stats
		int GetHeavyTasksInFlight();
		uint64_t GetSlowTasks();
		uint64_t GetVerySlowTasks();

		/** @brief Returns a copy of the top-N slowest task records from the last build, sorted descending. */
		std::vector<CompilationSet::SlowTaskRecord> GetTopSlowTasks(size_t n = 3);
		std::optional<CompilationSet::ParallelismStats> GetParallelismStats();

		/**
		 * @brief Clears all shaders of a specific type from the shader map.
		 *
		 * This function removes all shaders of the specified type (`RE::BSShader::Type`) from the shader map.
		 *
		 * @param a_type The shader type (e.g., Grass, Sky, Water) to be cleared from the map.
		 */
		void ClearShaderMap(RE::BSShader::Type a_type);
		void InsertModifiedShaderMap(const std::string& a_shader, std::chrono::time_point<std::chrono::system_clock> a_time);
		std::chrono::time_point<std::chrono::system_clock> GetModifiedShaderMapTime(const std::string& a_shader);

		/**
		 * @brief Starts compile jobs for what is queued, while fewer run than the scheduler's background arena allows: every worker
		 * while no world frame renders, a quarter of them in the world. Each job takes the best queued task
		 * when it starts. Any thread, without compilationMutex.
		 */
		void DispatchCompilations();
		/** @brief Compile jobs queued or running. */
		uint32_t GetCompilationJobs() const { return compilationSet.dispatchedTasksInFlight.load(std::memory_order_relaxed); }
		/** @brief How many compile jobs may run at once now: the background arena's width, less the normal arena's. */
		static uint32_t GetCompilationJobLimit();
		/** @brief Switches compilation mode, dropping unstarted precompiles when entering background mode, and wakes the dispatcher. */
		void SetBackgroundCompilation(bool value);
		std::atomic_bool backgroundCompilation{ false };
		bool menuLoaded = false;

		enum class LightingShaderTechniques
		{
			None = 0,
			Envmap = 1,
			Glowmap = 2,
			Parallax = 3,
			Facegen = 4,
			FacegenRGBTint = 5,
			Hair = 6,
			ParallaxOcc = 7,
			MTLand = 8,
			LODLand = 9,
			Snow = 10,  // unused
			MultilayerParallax = 11,
			TreeAnim = 12,
			LODObjects = 13,
			MultiIndexSparkle = 14,
			LODObjectHD = 15,
			Eye = 16,
			Cloud = 17,  // unused
			LODLandNoise = 18,
			MTLandLODBlend = 19,
		};

		/** @brief Lighting pass enum of the first technique (None, no flags). */
		static constexpr uint32_t LightingTechniqueStart = 0x4800002D;

		/** @brief Decodes the lighting technique from a Lighting shader descriptor. */
		static constexpr LightingShaderTechniques GetLightingTechnique(uint32_t a_descriptor)
		{
			return static_cast<LightingShaderTechniques>(SShaderCache::GetTechnique(a_descriptor));
		}

		/** @brief Decodes the lighting technique from a Lighting shader pass enum. */
		static constexpr LightingShaderTechniques GetLightingPassTechnique(uint32_t a_passEnum)
		{
			return GetLightingTechnique(a_passEnum - LightingTechniqueStart);
		}

		enum class LightingShaderFlags
		{
			VC = 1 << 0,
			Skinned = 1 << 1,
			ModelSpaceNormals = 1 << 2,
			// Bits 3-8 hold light counts in raw techniques and are free in vanilla shader descriptors.
			// Community Shaders start
			TruePbr = 1 << 3,
			Deferred = 1 << 4,
			LandscapeSeams = 1 << 5,  // Runtime pixel bit: stripped from lookups, read by Lighting.hlsl
			PbrMato = 1 << 6,         // Pixel descriptor only; raw techniques carry a shadow light count here.
			// Community Shaders end
			Specular = 1 << 9,
			SoftLighting = 1 << 10,
			RimLighting = 1 << 11,
			BackLighting = 1 << 12,
			ShadowDir = 1 << 13,
			DefShadow = 1 << 14,
			ProjectedUV = 1 << 15,
			AnisoLighting = 1 << 16,  // Reused for glint with PBR
			AmbientSpecular = 1 << 17,
			WorldMap = 1 << 18,
			BaseObjectIsSnow = 1 << 19,
			DoAlphaTest = 1 << 20,
			Snow = 1 << 21,
			CharacterLight = 1 << 22,
			AdditionalAlphaMask = 1 << 23
		};

		enum class BloodSplatterShaderTechniques
		{
			Splatter = 0,
			Flare = 1,
		};

		enum class DistantTreeShaderTechniques
		{
			DistantTreeBlock = 0,
			Depth = 1,
		};

		enum class DistantTreeShaderFlags
		{
			Deferred = 1 << 8,
			AlphaTest = 1 << 16,
		};

		enum class SkyShaderTechniques
		{
			SunOcclude = 0,
			SunGlare = 1,
			MoonAndStarsMask = 2,
			Stars = 3,
			Clouds = 4,
			CloudsLerp = 5,
			CloudsFade = 6,
			Texture = 7,
			Sky = 8,
		};

		enum class GrassShaderTechniques
		{
			RenderDepthStencil = 7,
			RenderDepth = 8,
			TruePbr = 9,
		};

		/** @brief Decodes the grass technique from a Grass shader descriptor. */
		static constexpr GrassShaderTechniques GetGrassTechnique(uint32_t a_descriptor)
		{
			return static_cast<GrassShaderTechniques>(a_descriptor & 0b1111);
		}

		enum class GrassShaderFlags
		{
			AlphaTest = 0x10000,
			SimpleShading = 0x20000,
			PbrNoFuzz = 0x40000,
			PbrNoDisplacement = 0x80000,
		};

		enum class ParticleShaderTechniques
		{
			Particles = 0,
			ParticlesGryColor = 1,
			ParticlesGryAlpha = 2,
			ParticlesGryColorAlpha = 3,
			EnvCubeSnow = 4,
			EnvCubeRain = 5,
		};

		enum class WaterShaderTechniques
		{
			Underwater = 8,  // 0x8
			Lod = 9,         // 0x9
			Stencil = 10,    // 0xA
			Simple = 11,     // 0xB
		};

		enum class WaterShaderFlags
		{
			Vc = 1 << 0,                // 0x1
			NormalTexCoord = 1 << 1,    // 0x2
			Reflections = 1 << 2,       // 0x4
			Refractions = 1 << 3,       // 0x8
			Depth = 1 << 4,             // 0x10
			Interior = 1 << 5,          // 0x20
			Wading = 1 << 6,            // 0x40
			VertexAlphaDepth = 1 << 7,  // 0x80
			Cubemap = 1 << 8,           // 0x100
			Flowmap = 1 << 9,           // 0x200
			BlendNormals = 1 << 10,     // 0x400
		};

		enum class EffectShaderFlags
		{
			Vc = 1 << 0,
			TexCoord = 1 << 1,
			TexCoordIndex = 1 << 2,
			Skinned = 1 << 3,
			Normals = 1 << 4,
			BinormalTangent = 1 << 5,
			Texture = 1 << 6,
			IndexedTexture = 1 << 7,
			Falloff = 1 << 8,
			AddBlend = 1 << 10,
			MultBlend = 1 << 11,
			Particles = 1 << 12,
			StripParticles = 1 << 13,
			Blood = 1 << 14,
			Membrane = 1 << 15,
			Lighting = 1 << 16,
			ProjectedUv = 1 << 17,
			Soft = 1 << 18,
			GrayscaleToColor = 1 << 19,
			GrayscaleToAlpha = 1 << 20,
			IgnoreTexAlpha = 1 << 21,
			MultBlendDecal = 1 << 22,
			AlphaTest = 1 << 23,
			SkyObject = 1 << 24,
			MsnSpuSkinned = 1 << 25,
			MotionVectorsNormals = 1 << 26,
			Deferred = 1 << 27
		};

		enum class UtilityShaderFlags : uint64_t
		{
			Vc = 1 << 0,
			Texture = 1 << 1,
			Skinned = 1 << 2,
			Normals = 1 << 3,
			BinormalTangent = 1 << 4,
			AlphaTest = 1 << 7,
			LodLandscape = 1 << 8,
			RenderNormal = 1 << 9,
			RenderNormalFalloff = 1 << 10,
			RenderNormalClamp = 1 << 11,
			RenderNormalClear = 1 << 12,
			RenderDepth = 1 << 13,
			RenderShadowmap = 1 << 14,
			RenderShadowmapClamped = 1 << 15,
			GrayscaleToAlpha = 1 << 15,
			RenderShadowmapPb = 1 << 16,
			AdditionalAlphaMask = 1 << 16,
			DepthWriteDecals = 1 << 17,
			DebugShadowSplit = 1 << 18,
			DebugColor = 1 << 19,
			GrayscaleMask = 1 << 20,
			RenderShadowmask = 1 << 21,
			RenderShadowmaskSpot = 1 << 22,
			RenderShadowmaskPb = 1 << 23,
			RenderShadowmaskDpb = 1 << 24,
			RenderBaseTexture = 1 << 25,
			TreeAnim = 1 << 26,
			LodObject = 1 << 27,
			LocalMapFogOfWar = 1 << 28,
			OpaqueEffect = 1 << 29,
			TruePbr = 1 << 30,
		};

	private:
		ShaderCache();
		void RecordShader(const std::string& key, const RE::BSShader& shader, ShaderCacheResult a_result);
		void ProcessCompilationSet(const org::async::TaskContext& a_context, SIE::ShaderCompilationTask task);

		~ShaderCache();

		bool isDiskCache = true;
		bool isDump = false;
		bool hideError = false;
		bool useFileWatcher = false;
		bool recachePending = false;

		std::stop_source ssource;
		CompilationSet compilationSet;
		/** @brief Finishes pendingReload once no compile job is queued or running. */
		void FinishReload();

		std::function<void()> pendingReload;  // Reload's activate until it ran. Render owner
		std::atomic<bool> clearRequested{ false };
		// The compile jobs' scope, made at the first dispatch. StopCompilation and Reload cancel it; after a reload a new one is made.
		// Under compilationSet.compilationMutex, with compilationStopped.
		org::async::Scope compileScope;
		bool compilationStopped = false;
		ankerl::unordered_dense::map<std::string, ShaderCacheResult> shaderMap{};
		std::mutex mapMutex;  // guard for shaderMap
		// Under mapMutex: bumped by every change of shaderMap, and the failed count as of the last GetCurrentFailedCount, which the
		// overlay asks every frame.
		std::uint64_t shaderMapChanges = 0;
		std::uint64_t failedCountChanges = UINT64_MAX;
		std::uint64_t failedCount = 0;
		ankerl::unordered_dense::map<std::string, system_clock::time_point> modifiedShaderMap{};  // hashmap when a shader source file last modified
		std::mutex modifiedMapMutex;                                                              // guard for modifiedShaderMap
		ankerl::unordered_dense::map<std::string, std::set<std::string>> hlslToShaderMap{};       // hashmap linking specific hlsl files to shader keys in shaderMap
		std::mutex hlslMapMutex;                                                                  // guard for hlslToShaderMap

		// efsw file watcher
		efsw::FileWatcher* fileWatcher = nullptr;
		efsw::WatchID watchID;
		UpdateListener* listener = nullptr;
	};

	// Inherits from the abstract listener class, and implements the the file action handler
	class UpdateListener : public efsw::FileWatchListener
	{
	public:
		/**
		 * @brief Updates the shader cache for a specific file path and determines whether to clear the cache.
		 *
		 * This function checks if the given file exists and is a shader file (with the ".hlsl" extension).
		 * It then updates the cache with the modified time for the shader file and marks shaders for recompilation
		 * based on the given path. If a specific shader is not found in the cache, it may trigger a cache clear.
		 *
		 * @param filePath The path of the shader file to update.
		 * @param cache Reference to the shader cache to update.
		 * @param clearCache A boolean flag indicating whether the entire cache should be cleared.
		 * @param fileDone A boolean flag that signals whether the update process is done for the current file.
		 *
		 * @note The function only processes files with an ".hlsl" extension and ignores directories.
		 * It assumes case-insensitive handling for shader types and extensions.
		 *
		 * @return Void. Updates internal state and modifies `clearCache` and `fileDone` by reference.
		 */
		void UpdateCache(const std::filesystem::path& filePath, SIE::ShaderCache* cache, bool& clearCache, bool& retFlag);
		void processQueue();
		void handleFileAction(efsw::WatchID, const std::string& dir, const std::string& filename, efsw::Action action, std::string) override;

	private:
		struct fileAction
		{
			efsw::WatchID watchID;
			std::string dir;
			std::string filename;
			efsw::Action action;
			std::string oldFilename;
		};
		std::mutex actionMutex;
		std::vector<fileAction> queue{};

	public:
		std::jthread fileWatcherThread;
	};
}
