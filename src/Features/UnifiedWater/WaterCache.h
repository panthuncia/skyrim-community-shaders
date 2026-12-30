#pragma once
#include <mutex>

/** @brief Manages cached water placement instructions for all worldspaces and LOD levels. */
class WaterCache
{
public:
	/** @brief Largest plausible worldspace extent in cells; plugins can set bounds far past any landscape. */
	static constexpr int32_t kMaxWorldspaceCells = 512;

	/** @brief Describes a single water tile placement with position, size, and water form data. */
	struct Instruction
	{
		union Form
		{
			uint32_t id;
			RE::TESWaterForm* ptr = nullptr;
		};

		uint32_t lodLevel{};
		Form form{};
		int32_t x{};
		int32_t y{};
		uint32_t size{};
		float waterHeight{};
	};

	/** @brief Thread-safe snapshot of asynchronous cache build progress. */
	struct BuildProgressSnapshot
	{
		uint32_t total{};
		uint32_t completed{};
		uint32_t failed{};
		uint32_t done{};
		bool active{};
		int64_t elapsedMs{};
	};

	/** @brief Any thread. The tiles of the LOD chunk that starts at cell x, y, or null if it has none. */
	std::shared_ptr<const std::vector<Instruction>> GetInstructions(RE::TESWorldSpace* worldSpace, uint32_t lodLevel, int32_t x, int32_t y) const;

	/** @brief Loads caches from disk, or generates them if not found. */
	bool LoadOrGenerateCaches();
	/** @brief a_atStart: the game's start waits for the build, so it takes every worker. */
	bool RegenerateCaches(bool a_atStart);
	/** @brief Generates disk caches for all valid worldspaces asynchronously. */
	bool GenerateCaches(bool a_atStart);

	/** @brief Main thread, before the game frees its forms: ends a running build and forgets the caches.
	 * @return True if the last build did not complete, so neither are the files on disk. */
	bool DropForms();

	/** @brief Returns whether an asynchronous cache build is currently running. */
	bool IsBuildRunning() const { return async.running.load(); }
	/** @brief Returns whether the last asynchronous cache build failed. */
	bool HasBuildFailed() const { return async.failed.load(); }

	/** @brief Main thread, after the build at the game's start. The engine keeps a copy of a plugin file for each thread that read it, with a
	 * buffer as large as the file; this gives them ordinary buffers. */
	void ShrinkPluginCopies();
	/** @brief Returns a thread-safe snapshot of the current build progress. */
	BuildProgressSnapshot GetBuildProgressSnapshot() const { return buildProgress.Snapshot(); }

private:
	struct WorldSpaceHeader
	{
		struct MinMax
		{
			int32_t minX{};
			int32_t minY{};
			int32_t maxX{};
			int32_t maxY{};
		};

		uint32_t label = Util::FCC("WTCH");
		int32_t width{};
		int32_t height{};
		MinMax bounds{};
		int32_t dataCount{};
	};

	struct Heights
	{
		float land = FLT_MAX;
		float water = FLT_MAX;
	};

	struct CellData
	{
		Heights heights{};
		RE::FormID formID{};
		RE::TESWaterForm* form = nullptr;
	};

	// Precache contains height data generated with sheson's extended Tamriel data set
	struct PreCache
	{
		WorldSpaceHeader header;
		// Cell XY map
		std::vector<Heights> heights;
	};

	// Per WorldSpace DiskCache that contains a list of instructions for water placement for all LOD levels in series
	struct DiskCache
	{
		WorldSpaceHeader header;
		std::vector<Instruction> instructions;
	};

	/** @brief The instructions of each LOD chunk with water, by ChunkKey. */
	using Chunks = ankerl::unordered_dense::map<std::uint64_t, std::vector<Instruction>>;
	/** @brief By worldspace. */
	using Worlds = ankerl::unordered_dense::map<RE::FormID, Chunks>;

	struct AsyncBuild
	{
		// Plus one the dispatch holds. The last to finish loads the caches.
		std::atomic<uint32_t> remaining{ 0 };
		std::atomic<bool> running{ false };
		std::atomic<bool> failed{ false };
		std::atomic<bool> cancelled{ false };  // DropForms: the jobs read no more forms
	};

	struct BuildProgress
	{
		std::atomic<uint32_t> total{ 0 };
		std::atomic<uint32_t> completed{ 0 };
		std::atomic<uint32_t> failed{ 0 };
		std::atomic<bool> active{ false };
		std::chrono::steady_clock::time_point t0{};

		void Start(uint32_t tot)
		{
			total.store(tot, std::memory_order_relaxed);
			completed.store(0, std::memory_order_relaxed);
			failed.store(0, std::memory_order_relaxed);
			t0 = std::chrono::steady_clock::now();
			active.store(true, std::memory_order_relaxed);
		}

		void Done(bool ok)
		{
			if (ok)
				completed.fetch_add(1, std::memory_order_relaxed);
			else
				failed.fetch_add(1, std::memory_order_relaxed);
		}

		void Stop() { active.store(false, std::memory_order_relaxed); }

		uint32_t DoneCount() const
		{
			return completed.load(std::memory_order_relaxed) + failed.load(std::memory_order_relaxed);
		}

		int64_t ElapsedMs() const
		{
			return duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		}

		BuildProgressSnapshot Snapshot() const
		{
			BuildProgressSnapshot s;
			s.total = total.load(std::memory_order_relaxed);
			s.completed = completed.load(std::memory_order_relaxed);
			s.failed = failed.load(std::memory_order_relaxed);
			s.done = s.completed + s.failed;
			s.active = active.load(std::memory_order_relaxed);
			s.elapsedMs = duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
			return s;
		}
	};

	BuildProgress buildProgress;

	/** @brief Never null. Replaced as a whole. */
	std::atomic<std::shared_ptr<const Worlds>> worlds{ std::make_shared<const Worlds>() };

	AsyncBuild async;
	// Each job adds its thread's copy at its end.
	std::mutex pluginCopiesMutex;
	ankerl::unordered_dense::set<RE::TESFile*> pluginCopies;

	bool LoadCaches();
	/** @brief The last one loads the caches and ends the build. */
	void FinishBuildJob();

	using PluginCopies = ankerl::unordered_dense::set<RE::TESFile*>;
	bool BuildDiskCache(RE::TESWorldSpace* worldSpace, DiskCache& diskCache);
	static void GenerateInstructions(int32_t lodLevel, DiskCache& diskCache, const std::vector<CellData>& cellData, int32_t& instructionCount);
	static Chunks ChunksOf(const std::vector<Instruction>& instructions);
	static std::vector<RE::TESWorldSpace*> GetValidWorldSpaces();
	static void GetLODCoords(int32_t lodLevel, int32_t x, int32_t y, int32_t& outX, int32_t& outY);

	static bool TryGetCellData(RE::TESWorldSpace* worldSpace, RE::TESFileArray* files, int32_t x, int32_t y, RE::FormID& outFormID, float& outWaterHeight, float& outLandHeight, PluginCopies& copies);
	static void ReadWaterData(RE::TESFile* file, float& waterHeight, RE::FormID& formID);
	static void ReadMinLandHeightData(RE::TESFile* file, float& minHeight);

	template <class T>
	static bool TryWriteCacheToFile(const std::string& name, const WorldSpaceHeader& header, const std::vector<T>& vec);

	template <class T>
	static bool TryReadCacheFromFile(const std::string& name, WorldSpaceHeader& header, std::vector<T>& vec);
};