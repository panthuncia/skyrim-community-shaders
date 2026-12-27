#pragma once

#include <array>
#include <atomic>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/**
 * @brief GPU profiler: the render graph's pass times (AddExternalSample) per frame, with rolling statistics (average, p95, p99).
 */
class Profiler
{
public:
	static constexpr uint32_t kHistorySize = 300;
	// Must exceed the longest legitimate gap between samples of a still-running pass;
	// the DynamicCubemaps state machine spreads its passes over 6 frames.
	static constexpr uint64_t kTimerRetireFrames = 60;

	/** @brief Circular buffer tracking per-timer timing samples with statistics. */
	struct RollingHistory
	{
		float history[kHistorySize]{};
		uint32_t head = 0;
		uint32_t count = 0;
		float lastMs = 0.0f;

		/** @brief Appends a timing sample, overwriting the oldest if full. */
		void PushSample(float ms)
		{
			history[head] = ms;
			head = (head + 1) % kHistorySize;
			if (count < kHistorySize)
				count++;
			lastMs = ms;
			sortedDirty = true;
		}

		/** @brief Gets the arithmetic mean of all buffered samples. */
		float GetAverage() const;

		/**
		 * @brief Gets an interpolated percentile from the buffered samples.
		 * @param p Percentile in [0, 100].
		 */
		float GetPercentile(float p) const;

	private:
		// Reuse one sorted snapshot for every percentile until the next sample arrives.
		mutable std::array<float, kHistorySize> sorted{};
		mutable bool sortedDirty = true;
	};

	/** @brief Snapshot of GPU timing data for a single named pass. */
	struct TimerResult
	{
		std::string name;
		float gpuTimeMs = 0.0f;
		// Rolling statistics, filled in only by GetStatistics.
		float avgMs = 0.0f;
		float p95Ms = 0.0f;
		float p99Ms = 0.0f;
		bool valid = false;

		const float* historyBuffer = nullptr;
		uint32_t historyHead = 0;
		uint32_t historyCount = 0;

		/**
		 * @brief Gets a history sample by age-ordered index (0 = oldest).
		 * @param index Zero-based index into the history ring buffer.
		 */
		float GetHistorySample(uint32_t index) const
		{
			if (!historyBuffer || index >= historyCount)
				return 0.0f;
			return historyBuffer[(historyHead - historyCount + index + kHistorySize) % kHistorySize];
		}
	};

	/** @brief Rolling wall-clock statistics of the interval between EndFrame calls. */
	struct FrameStats
	{
		float lastMs = 0.0f;
		float avgMs = 0.0f;
		float p95Ms = 0.0f;
		float p99Ms = 0.0f;
		uint32_t count = 0;
	};

	/** @brief Resets all state; samples are taken from here on. */
	void Initialize();

	/** @brief Drops every timer and stops taking samples. */
	void Release();

	/**
	 * @brief Records a zero sample for a pass skipped on purpose this frame, so its row reads 0 instead of its last cost.
	 * @param name Pass identifier, as given to AddExternalSample. Ignored if that pass has an external sample waiting for the next
	 * collection, or has no row yet.
	 * @note Needs an active profiler: a mark made while no profiling frame is open is dropped. Zero samples do not keep a row alive, so a
	 * pass that stays skipped still retires.
	 */
	void MarkPassSkipped(std::string_view name);

	/** @brief Ends the current profiling frame, and begins the next one while timing is active, so frames are contiguous. */
	void EndFrame();

	/**
	 * @brief Keeps pass timing running for the next few frames; call it each frame a consumer reads the results.
	 * @param frameCount Frames to stay active for. Timing stops once no consumer has asked within that window.
	 * A shorter request never cuts a longer one short, so the overlay cannot end a DevBench window.
	 */
	void KeepActive(uint32_t frameCount = 2)
	{
		const uint64_t until = frameCounter.load(std::memory_order_relaxed) + frameCount;
		uint64_t current = activeUntilFrame.load(std::memory_order_relaxed);
		while (current < until && !activeUntilFrame.compare_exchange_weak(current, until, std::memory_order_relaxed)) {
		}
	}
	/**
	 * @brief True while a consumer asked for timings within its KeepActive window. Never before the first KeepActive: frame 0
	 * would otherwise read as inside an empty window, and the render graph would time every kept recording while a session loads.
	 */
	bool IsActive() const
	{
		const uint64_t until = activeUntilFrame.load(std::memory_order_relaxed);
		return until && frameCounter.load(std::memory_order_relaxed) <= until;
	}

	/**
	 * @brief Adds a GPU time from the render graph's pass timestamps.
	 *
	 * These timings are read back a frame or more late, several frames' at once or none in a frame. Each sample therefore names
	 * the render frame its work was submitted in, and the samples of one render frame make one history sample, taken once
	 * samples of kExternalSettleFrames later frames arrived. Times of one name within a frame add up.
	 * @param a_frame The render frame (State::frameCount) the work was submitted in.
	 */
	void AddExternalSample(std::string_view a_name, float a_gpuMs, uint64_t a_frame);

	/** @brief Whether the render graph times its passes on the GPU this session. Set once, when its runtime starts. */
	void SetGraphGpuTimes(bool a_on) { graphGpuTimes = a_on; }

	/** @brief False when nothing gives a GPU time: the render graph times no pass. */
	bool GpuTimesAvailable() const { return graphGpuTimes; }

	/** @brief Gets the live timings and history from the last collected frame. Rolling statistics are left at zero; see GetStatistics. */
	const std::vector<TimerResult>& GetResults() const { return results; }

	/**
	 * @brief Computes the rolling statistics of every tracked pass.
	 * Re-sorts every history that gained samples since the last call, so callers should throttle it.
	 * Not synchronized: call it only on the thread that calls EndFrame, like GetResults.
	 * @param timerPrefix Includes only passes starting with this prefix, or all passes when empty.
	 */
	std::vector<TimerResult> GetStatistics(std::string_view timerPrefix = {}) const;

	/**
	 * @brief Gets the present-cadence frame interval statistics, tracked even while GPU timing is off.
	 * Re-sorts the history if it gained a sample, so callers should throttle it.
	 * Not synchronized: call it only on the thread that calls EndFrame, like GetResults.
	 */
	FrameStats GetFrameStats() const;

	/** @brief Gets the sum of every pass's current GPU time (the values GetResults gives), in milliseconds. */
	float GetTotalTimeMs() const { return totalTimeMs; }

private:
	/** @brief Pass names marked skipped for one frame. The string slots are reused, so marking allocates only on first use. */
	struct SkipMarks
	{
		std::vector<std::string> names;
		uint32_t count = 0;

		void Add(std::string_view name);
	};

	bool graphGpuTimes = true;
	bool initialized = false;
	bool frameActive = false;
	// A frame ended and its skip marks wait for the next collection.
	bool frameClosed = false;
	// The skip marks of the open frame, or of the closed one.
	SkipMarks skipped;
	static double QpcTicksToMs();

	uint64_t lastLoggedFrame = 0;
	double ticksToMs = QpcTicksToMs();
	std::atomic<uint64_t> frameCounter{ 0 };
	std::atomic<uint64_t> activeUntilFrame{ 0 };
	RollingHistory frameHistory;
	int64_t lastFrameTicks = 0;

	std::vector<TimerResult> results;

	struct KnownTimer
	{
		std::string name;
		RollingHistory gpu;
		uint64_t lastSampleFrame = 0;  // frameCounter at its last sample
	};
	// External samples by the render frame they were submitted in, until that frame settles (AddExternalSample).
	static constexpr uint64_t kExternalSettleFrames = 2;
	static constexpr size_t kMaxExternalFrames = 16;
	std::map<uint64_t, std::unordered_map<std::string, float>> pendingExternal;
	std::vector<KnownTimer> knownTimers;
	std::unordered_map<std::string, size_t> knownTimerIndex;
	uint64_t collectedFrames = 0;
	float totalTimeMs = 0.0f;

	/** @brief Collects what finished since the last frame, and opens the next one while timing is active. */
	void BeginFrame();
	/** @brief Takes the ended frame's skip marks and the settled samples, then rebuilds the results. */
	void CollectResults();
	/**
	 * @brief Pushes one history sample per name for each settled render frame of external samples, and leaves the newest one's times in
	 * activeTimers. False when none settled.
	 */
	bool CollectExternalFrames(std::unordered_map<std::string, float>& activeTimers);
	/** @brief Whether an external sample of this name waits for its frame to settle. */
	bool ExternalPending(const std::string& a_name) const;
	/** @brief The timer of this name, made on first use. */
	KnownTimer& Known(const std::string& a_name);

	/** @brief Pushes a zero sample for each marked pass that has a row and no external sample waiting, and clears the marks. */
	void PushSkipSamples();

	/** @brief Drops timers that have not been sampled for kTimerRetireFrames, so disabled passes stop reporting stale values. */
	void RetireStaleTimers();
	void LogResultsIfRequested();

	/** @brief Repoints knownTimerIndex at the current knownTimers positions after an erase. */
	void RebuildTimerIndex();
};
