#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct NativeVulkanDeviceInfo;

namespace org
{
	class GraphHost;
}

/**
 * @brief GPU hardware counters per named range, through the GPU vendor's profiler library.
 *
 * A capture measures a set of metrics over the render graph's passes and the ranges graph-recorded work pushes with
 * PushCommandBufferRange. Each frame is one profiler pass, bracketed around the swap chain's Present (OnPresentBegin /
 * OnPresentEnd); the metrics need as many passes as the chip's counters allow per pass, so a sample takes several frames. A
 * capture collects one or more samples, then publishes a CaptureResult (and appends it to a CSV next to the log).
 *
 * One front end, and a backend per GPU vendor, both on the native Vulkan device (RegisterVulkanDevice). D3D12 and other GPUs
 * have none.
 * - NVIDIA, Nsight Perf (NVPERF_ENABLED, CMake NVPERF_SUPPORT): OpenRenderGraph's Telemetry/NvPerfCapture on the graphics
 *   queue. nvperf_grfx_host.dll is delay-loaded from Data/SKSE/Plugins/CommunityShaders/bin. A missing library disables
 *   profiling without failing the plugin load.
 * - Intel, the driver's own counters (always built; no library): VK_KHR_performance_query, enabled when the device is created, so
 *   it is only available when asked for at startup: CS_INTEL_GPU_CAPTURE=1 (the Intel GPU capture setting), or a headless
 *   capture or trace switch.
 *
 * Requests come from any thread (the Remote Control panel, the devbench tool) and, for headless runs, from the
 * CS_GPU_COUNTERS_* switches (also read under their older CS_NVPERF_ names); every profiler call runs on the render
 * thread or the graph's recording threads.
 */
namespace GpuCounters
{
	/// One metric as the metrics evaluator names it (e.g. "sm__throughput"), with the evaluator's enums.
	struct MetricRequest
	{
		std::string name;
		std::uint8_t metricType = 0;  // NVPW_MetricType
		std::uint8_t rollupOp = 0;    // NVPW_RollupOp
		std::uint16_t submetric = 0;  // NVPW_Submetric
	};

	struct CaptureConfiguration
	{
		std::vector<MetricRequest> metrics;  // empty: DefaultMetrics()
		// Range names to measure; a trailing '*' matches every name with that prefix. Empty: every range.
		std::vector<std::string> ranges;
		std::uint32_t samples = 1;        // frames' worth of counters to collect, one after another
		std::uint32_t delayFrames = 0;    // frames to wait before the first pass
	};

	/// A counter the GPU has, as its driver describes it.
	struct CounterInfo
	{
		std::string name, category, description;
	};

	/// One measured range of one sample; values follow CaptureResult::metrics.
	struct RangeResult
	{
		std::uint32_t sample = 0;
		std::string name;
		std::uint32_t occurrence = 0;
		std::vector<double> values;
	};

	/// The ranges matching one filter (or one name, with no filters), per frame: counters summed, rates weighted by each
	/// range's gpu__time_duration. A value a replay pass could not complete (NaN) is left out and counted.
	struct RangeSummary
	{
		std::string name;
		double occurrencesPerFrame = 0.0;
		std::uint32_t incomplete = 0;
		std::vector<double> values;
		/// Values per sample, [metric][sample]: counters summed over the sample's ranges (0 without one), rates weighted by
		/// range time (NaN without one); NaN where every contribution was incomplete.
		std::vector<std::vector<double>> perSample;
	};

	struct CaptureResult
	{
		std::uint64_t id = 0;
		bool success = false;
		std::string error;
		std::string chipName;
		std::uint64_t startFrame = 0;
		std::uint64_t endFrame = 0;
		std::uint32_t samples = 0;
		std::size_t passesPerSample = 0;
		std::uint64_t droppedRanges = 0;
		std::uint64_t droppedTraceBytes = 0;
		std::vector<std::string> ranges;  // the requested filters
		std::vector<MetricRequest> metrics;
		std::vector<MetricRequest> unsupportedMetrics;
		std::vector<RangeResult> rangeResults;
		std::vector<RangeSummary> summary;
		// Selected graph passes that ran on a queue the profiler does not measure (compute, copy): never in rangeResults.
		std::vector<std::string> otherQueueRanges;
		std::filesystem::path csvPath;
	};

	enum class CaptureState
	{
		Idle,
		Waiting,    // requested; waiting for its first pass
		Capturing,  // passes are being submitted
		Decoding,   // every pass of a sample is submitted; waiting for the GPU
		Done,
		Failed,
	};

	struct Status
	{
		CaptureState state = CaptureState::Idle;
		std::uint64_t captureId = 0;
		std::uint32_t sample = 0;
		std::uint32_t samples = 0;
		std::size_t pass = 0;
		std::size_t passes = 0;
		std::string error;
	};

	struct DeviceInfo
	{
		bool built = false;      // false in Release builds
		bool probed = false;     // Probe() has run
		bool available = false;  // library loaded and initialized
		bool gpuSupported = false;
		// The profiler and API, once the render graph registered its device. Nsight Perf learns the chip at its first capture:
		// until then chipName is empty and gpuSupported means the library initialized (the capture fails if the chip lacks it).
		std::string backend;
		std::string deviceName;
		std::string chipName;
		std::string error;
		std::filesystem::path libraryPath;
	};

	/// Loads the backend's library and identifies the GPU, once. Thread-safe; needs the render graph's registration (until then
	/// it reports unavailable and retries on the next call).
	/// @return Whether the GPU supports the range profiler.
	bool Probe();
	DeviceInfo GetDeviceInfo();

	/// Every counter the GPU has, when the backend can list them (Intel). Empty before Probe.
	std::vector<CounterInfo> Counters();
	/// The chosen backend's defaults. Nsight Perf: time, throughput of the main units, the instruction mix and the warp stall
	/// reasons. Intel: every counter of its list the GPU has.
	std::vector<MetricRequest> DefaultMetrics();
	/// Parses "name[:counter|ratio|throughput|active|elapsed|percycle]" (default counter).
	bool ParseMetric(std::string_view text, MetricRequest& metric, std::string& error);
	/// The inverse of ParseMetric.
	std::string FormatMetric(const MetricRequest& metric);
	/// The name a metric's values are reported under (e.g. "sm__throughput.avg.pct_of_peak_sustained_elapsed").
	std::string MetricLabel(const MetricRequest& metric);

	/**
	 * @brief Once the render graph runs on the native Vulkan device, before its first frame: the backend of the device's GPU, with
	 * the device, its graphics queue, and the graph host for its pass ranges and frame slots. Its callbacks only test a flag until
	 * a capture arms; the library loads at Probe. Not called on D3D12.
	 */
	void RegisterVulkanDevice(const NativeVulkanDeviceInfo& a_info, org::GraphHost& a_host);
	/// Whether the native Vulkan device should be made with the driver's own counters (Intel): the Intel GPU capture is on, or a
	/// headless run is requested. Read when the device is created.
	bool DriverCountersRequested();

	/// Queues a capture; it starts at the next Present. Fails while another is pending or running.
	bool RequestCapture(const CaptureConfiguration& configuration, std::uint64_t& captureId, std::string& error);
	/// Stops the pending or running capture; it completes as failed.
	void CancelCapture();
	Status GetStatus();
	std::shared_ptr<const CaptureResult> LatestResult();
	/// Called on the render thread whenever a capture completes or fails.
	void SetCompletionCallback(std::function<void(const CaptureResult&)> callback);
	std::filesystem::path CsvPath();

	/// Render thread: before the frame's Present (ends the frame's pass, so the overlay is not measured).
	void OnPresentBegin();
	/// Render thread: after the frame's Present (decodes, then begins the next frame's pass).
	void OnPresentEnd();

	/// Whether graph-recorded work should push its own ranges (a capture is armed, or the pass being
	/// recorded on this thread is timed by a timestamp trace). Cheap.
	bool CommandBufferRangesActive() noexcept;
	/**
	 * @brief A range inside a graph pass's own recording (e.g. the parts of DCLF's colour pass), in its native command
	 * buffer (VkCommandBuffer), when a capture is armed and selects a_name. The profiler measures one nesting level, so
	 * select these names without the enclosing pass's. While a timestamp trace times the pass's recording, it is also a
	 * timestamp sub-range (Timestamps::Range::nested).
	 * @return Whether it was pushed: pass it to PopCommandBufferRange in the same command buffer.
	 */
	bool PushCommandBufferRange(void* a_nativeCommandBuffer, const char* a_name);
	void PopCommandBufferRange(void* a_nativeCommandBuffer, bool a_pushed);
}

#if defined(CS_RELEASE_PROFILE)
// Release builds compile the GPU counters out: no backend is built, and the panels say so (DeviceInfo::built is false).
namespace GpuCounters
{
	inline bool Probe() { return false; }
	inline DeviceInfo GetDeviceInfo() { return {}; }
	inline std::vector<CounterInfo> Counters() { return {}; }
	inline std::vector<MetricRequest> DefaultMetrics() { return {}; }
	inline bool ParseMetric(std::string_view, MetricRequest&, std::string& error)
	{
		error = "GPU counters are not in Release builds";
		return false;
	}
	inline std::string FormatMetric(const MetricRequest& metric) { return metric.name; }
	inline std::string MetricLabel(const MetricRequest& metric) { return metric.name; }
	inline void RegisterVulkanDevice(const NativeVulkanDeviceInfo&, org::GraphHost&) {}
	inline bool DriverCountersRequested() { return false; }
	inline bool RequestCapture(const CaptureConfiguration&, std::uint64_t&, std::string& error)
	{
		error = "GPU counters are not in Release builds";
		return false;
	}
	inline void CancelCapture() {}
	inline Status GetStatus() { return {}; }
	inline std::shared_ptr<const CaptureResult> LatestResult() { return nullptr; }
	inline void SetCompletionCallback(std::function<void(const CaptureResult&)>) {}
	inline std::filesystem::path CsvPath() { return {}; }
	inline void OnPresentBegin() {}
	inline void OnPresentEnd() {}
	// A kept recording's own sub-range timestamps (a pass timing parts of itself) need no counters backend: Release records
	// them too, while the recordings time their passes (GpuCounters.cpp).
	bool CommandBufferRangesActive() noexcept;
	bool PushCommandBufferRange(void*, const char* a_name);
	void PopCommandBufferRange(void*, bool a_pushed);
}
#endif
