#if defined(NVPERF_ENABLED)

// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/RemoteControl/GpuCountersBackend.h"

#	include "RenderGraph/BuildManager.h"
#	include "RenderGraph/Native/NativeInterop.h"
#	include "RenderGraph/Native/Native.h"

#	include <OpenRenderGraph/Host/GraphHostClass.h>
#	include <Telemetry/NvPerfCapture.h>

#	include <atomic>
#	include <format>
#	include <mutex>
#	include <string>
#	include <cstring>
#	include <set>
#	include <vector>

/*
 * NvPerf's backend: OpenRenderGraph's Telemetry/NvPerfCapture on the native device's graphics queue, under
 * QueueControl::Boundaries: the profiler's queue calls are made only at its frame boundaries, under the queue's lock
 * (Native::RunOnGraphicsQueue).
 *
 * - Each frame is one profiler pass, with its boundary just before Present.
 * - The graph's passes get their ranges through the graph host's per-pass hooks, and graph-recorded work (DCLF's colour pass
 *   parts) through PushCommandBufferRange.
 * - Ranges record from the capture's arming; its first pass begins the host's frame slots later, once every command
 *   buffer that can execute in it (the graph's epochs are recorded ahead) was recorded while armed. Arming rebuilds the
 *   graph, so recordings kept across frames (a revision's epochs) are recorded again with their ranges, and so does
 *   disarming, so that none carries a session's ranges into the next.
 * - A sample is one armed capture of the profiler; a capture of several samples arms it again after each one.
 * - The profiler measures one nesting level, names the chip at the first capture, and decodes at the last pass's boundary, so
 *   a sample is never seen Decoding.
 */
namespace GpuCounters::detail
{
	namespace
	{
		namespace nvperf = org::telemetry::nvperf;
		namespace gpu_capture = basic_telemetry::gpu_capture;

		constexpr const char* kQueueName = "Graphics";

		class VulkanBackend;
		// The one backend: the graph host keeps callbacks into it until the process ends, so it is never destroyed.
		VulkanBackend* g_backend = nullptr;
		// Set while a capture is armed: the graph's pass ranges and graph-recorded ranges are pushed. Read on the graph
		// host's recording threads.
		std::atomic<bool> g_recording{ false };

		// Per recording thread: whether each open graph pass pushed its range (a bit per nesting level, innermost lowest),
		// so a pass ends its range only when it began one, even when arming changes in between.
		thread_local std::uint64_t t_passRangeBits = 0;
		thread_local std::uint32_t t_passRangeDepth = 0;

		// The graph passes that began on another queue (the compute or copy queue) while armed: the profiler measures the
		// graphics queue alone, so a capture reports them as selected but unmeasured (CaptureResult::otherQueueRanges).
		std::mutex g_otherQueueMutex;
		std::set<std::string> g_otherQueueRanges;

		// Frames a capture waits after arming for the graph to record again with its ranges before it fails.
		constexpr std::uint64_t kArmTimeoutFrames = 600;
		constexpr std::uint64_t kNoPass = ~std::uint64_t(0);

		Step Finished(std::string a_error)
		{
			return Step{ .finished = true, .error = std::move(a_error) };
		}

		MetricRequest FromCapture(const gpu_capture::MetricRequest& a_metric)
		{
			MetricRequest metric;
			metric.name = a_metric.name;
			metric.metricType = a_metric.metricType;
			metric.rollupOp = a_metric.rollupOp;
			metric.submetric = a_metric.submetric;
			return metric;
		}

		class VulkanBackend final : public Backend
		{
		public:
			const char* Profiler() const noexcept override { return "Nsight Perf"; }
			std::vector<MetricRequest> DefaultMetrics() const override { return NvPerfDefaultMetrics(); }

			// The device's queue and the graph host's hooks. Nothing here loads the library.
			void Register(const NativeVulkanDeviceInfo& a_info, org::GraphHost& a_host)
			{
				target.backend = rhi::Backend::Vulkan;
				target.instance = a_info.instance;
				target.physicalDevice = a_info.physicalDevice;
				target.device = a_info.device;
				target.queue = a_info.graphicsQueue;
				target.getInstanceProcAddr = reinterpret_cast<void*>(a_info.getInstanceProcAddr);
				target.getDeviceProcAddr = reinterpret_cast<void*>(a_info.getInstanceProcAddr(a_info.instance, "vkGetDeviceProcAddr"));
				target.name = kQueueName;
				if (const auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(a_info.getInstanceProcAddr(a_info.instance, "vkGetPhysicalDeviceProperties"))) {
					VkPhysicalDeviceProperties properties{};
					getProperties(a_info.physicalDevice, &properties);
					deviceName = properties.deviceName;
				}
				lead = a_host.FramesInFlight() + 1;
				host = &a_host;

				g_backend = this;
				logger::info("[NvPerf] registered on the native device's graphics queue");
				// The graph's passes: their ranges recorded in their own command lists (under QueueControl::Boundaries a range
				// only records; the frame boundaries make every queue call). Set now, while no frame executes; until a capture
				// arms they only test g_recording.
				a_host.SetGpuPassRangeCallbacks(
					[](rhi::CommandList a_commandList, rhi::Queue, const char* a_queueName, const char* a_passName) {
						const bool recording = g_recording.load(std::memory_order_acquire);
						if (recording && a_queueName && a_passName && std::strcmp(a_queueName, kQueueName) != 0) {
							std::lock_guard lock(g_otherQueueMutex);
							g_otherQueueRanges.emplace(a_passName);
						}
						const bool pushed = recording && nvperf::PushRange(g_backend->target, rhi::vulkan::get_cmd_list(a_commandList), a_queueName, a_passName);
						t_passRangeBits = (t_passRangeBits << 1) | (pushed ? 1u : 0u);
						++t_passRangeDepth;
					},
					[](rhi::CommandList a_commandList, rhi::Queue) {
						if (!t_passRangeDepth)
							return;
						const bool pushed = (t_passRangeBits & 1u) != 0;
						t_passRangeBits >>= 1;
						--t_passRangeDepth;
						if (pushed)
							nvperf::PopRange(rhi::Backend::Vulkan, rhi::vulkan::get_cmd_list(a_commandList));
					});
			}

			bool Probe(DeviceInfo& a_device) override
			{
				a_device.probed = true;
				a_device.deviceName = deviceName;
				if (!LoadHostLibrary(a_device))
					return false;
				if (!nvperf::LoadLibraryFrom(a_device.libraryPath) || !nvperf::Available()) {
					a_device.error = "the Nsight Perf library could not be initialized (non-NVIDIA GPU or old driver?)";
					return false;
				}
				a_device.available = true;
				nvperf::SetQueueControl(nvperf::QueueControl::Boundaries);
				// Logs the chip and whether the profiler supports it; the capture itself fails cleanly when it does not.
				nvperf::LogStartupProbe(target);
				a_device.gpuSupported = true;
				return true;
			}

			bool Begin(Capture& a_capture, const std::string&, std::string& a_error) override
			{
				if (draining) {
					a_error = "the previous capture is still finishing on the GPU; retry in a few frames";
					return false;
				}
				gpu_capture::CaptureConfiguration configuration{};
				for (const auto& range : a_capture.configuration.ranges)
					configuration.passes.push_back({ range, kQueueName });
				for (const auto& metric : a_capture.configuration.metrics) {
					gpu_capture::MetricRequest request{};
					request.name = metric.name;
					request.metricType = metric.metricType;
					request.rollupOp = metric.rollupOp;
					request.submetric = metric.submetric;
					// A metric the chip lacks is reported unsupported rather than failing the capture.
					request.required = false;
					configuration.metrics.push_back(std::move(request));
				}
				if (!nvperf::ConfigureCapture(configuration, a_error))
					return false;
				// The front end writes the one CSV, from the result.
				nvperf::SetCsvPath({});
				armed = false;
				return true;
			}

			void PresentBegin(Capture* a_capture) override
			{
				++frame;
				// A capture that ended before the profiler finished: its passes still need their boundaries until it does
				// (with nothing recording, it fails within a few frames).
				if (draining) {
					if (nvperf::CaptureComplete()) {
						(void)nvperf::TakeCaptureResult();
						draining = false;
					} else {
						FrameBoundary();
					}
					return;
				}
				// While a capture is armed, each Present ends the frame's profiler pass and begins the next, in the queue's order.
				if (a_capture && armed && frame >= firstPassFrame) {
					FrameBoundary();
					if (!a_capture->passesPerSample || a_capture->passesSubmitted < a_capture->passesPerSample)
						++a_capture->passesSubmitted;
				}
			}

			Step Advance(Capture& a_capture) override
			{
				if (armed && nvperf::CaptureComplete()) {
					auto result = nvperf::TakeCaptureResult();
					Disarm();
					if (!result)
						return Finished("the profiler completed without a result");
					if (!result->success && !result->droppedRanges && !result->droppedTraceBytes)
						return Finished(result->error.empty() ? "the profiler failed" : result->error);
					Collect(a_capture, *result);
					if (++a_capture.sample >= a_capture.configuration.samples)
						return Finished({});
					// The next sample arms once every command buffer recorded under this one (its ranges in it) has executed:
					// one executing in the next session's passes crashes the profiler.
					nextArmFrame = frame + lead;
				}
				if (!armed && frame < nextArmFrame)
					return Step{ .state = CaptureState::Waiting };
				if (!armed) {
					std::string error;
					if (!nvperf::ArmCapture(a_capture.sample, error))
						return Finished(error);
					armed = true;
					g_recording.store(true, std::memory_order_release);
					// A revision's epochs (DCLF's) are recorded once and submitted until the revision changes, so recordings
					// made before arming would execute in the passes without their ranges: a rebuild records them all again,
					// and the frame after it waits for the new ones, well within the lead.
					RenderGraph::Builds::Ask({ .all = true }, "NvPerf profiling");
					// The first pass waits for facts, not a frame count: the rebuild done and ranges recorded into the new
					// recordings (the graph's epochs record asynchronously, so a fixed lead can measure a frame whose lists
					// predate the arming: no ranges, or a capture failing within the profiler's 8 frames), then the host's
					// frame slots for every list recorded before it to have executed.
					armGeneration = host->BuildGeneration();
					armFrame = frame;
					firstPassFrame = kNoPass;
					a_capture.passesSubmitted = 0;
				}
				if (firstPassFrame == kNoPass) {
					if ((frame - armFrame) % 120 == 60)
						// The graph builds at its owner's build point (DCLF's frame start, in game): none runs on a loading screen or the main menu.
						logger::info("[NvPerf] waiting for the graph's recordings with ranges: build generation {} (armed at {}), rebuild {}, {} ranges recorded",
							host->BuildGeneration(), armGeneration, host->RebuildRequested() ? "requested" : "not requested", nvperf::RangesRecordedSinceArm());
					if (host->BuildGeneration() > armGeneration && nvperf::RangesRecordedSinceArm() > 0)
						firstPassFrame = frame + lead;
					else if (frame - armFrame > kArmTimeoutFrames)
						return Finished(std::format("no selected range was recorded within {} frames of arming (graph {}rebuilt); check the range names",
							kArmTimeoutFrames, host->BuildGeneration() > armGeneration ? "" : "not "));
				}
				if (frame < firstPassFrame)
					return Step{ .state = CaptureState::Waiting };
				// The profiler sizes the sample at its first pass: for the status only.
				if (a_capture.sample == 0)
					a_capture.passesPerSample = nvperf::ScheduledPassCount();
				return Step{ .state = CaptureState::Capturing };
			}

			void End(Capture&) override
			{
				if (!armed)
					return;
				Disarm();
				if (nvperf::CaptureComplete())
					(void)nvperf::TakeCaptureResult();
				else
					draining = true;
			}

			std::vector<std::string> TakeOtherQueueRanges() override
			{
				std::lock_guard lock(g_otherQueueMutex);
				std::vector<std::string> taken(g_otherQueueRanges.begin(), g_otherQueueRanges.end());
				g_otherQueueRanges.clear();
				return taken;
			}

			bool CommandBufferRangesActive() const noexcept override
			{
				return g_recording.load(std::memory_order_relaxed);
			}

			bool PushCommandBufferRange(void* a_commandBuffer, const char* a_name) override
			{
				return g_recording.load(std::memory_order_relaxed) && nvperf::PushRange(target, a_commandBuffer, kQueueName, a_name);
			}

			void PopCommandBufferRange(void* a_commandBuffer, bool a_pushed) override
			{
				if (a_pushed)
					nvperf::PopRange(rhi::Backend::Vulkan, a_commandBuffer);
			}

		private:
			// The frame's pass ends and the next one begins, with the queue locked.
			void FrameBoundary()
			{
				RenderGraph::Engine::Native::RunOnGraphicsQueue(
					nullptr,
					[](void* a_user, VkQueue) {
						auto& self = *static_cast<VulkanBackend*>(a_user);
						nvperf::EndFrameCapture(self.target, self.frame);
						nvperf::BeginFrameCapture(self.target, self.frame + 1);
					},
					this);
			}

			// Ranges stop recording.
			void Disarm()
			{
				armed = false;
				g_recording.store(false, std::memory_order_release);
				// The recordings kept across frames (a revision's epochs) recorded while armed hold this session's ranges: recorded
				// again, so that none executes in a later session.
				RenderGraph::Builds::Ask({ .all = true }, "NvPerf profiling");
			}

			// A sample's ranges, in the front end's form; the first sample also names the metrics and the chip.
			void Collect(Capture& a_capture, const gpu_capture::CaptureResult& a_result)
			{
				auto& result = a_capture.result;
				if (!a_capture.sample) {
					result.metrics.clear();
					for (const auto& metric : a_result.metrics)
						result.metrics.push_back(FromCapture(metric));
					result.unsupportedMetrics.clear();
					for (const auto& metric : a_result.unsupportedMetrics)
						result.unsupportedMetrics.push_back(FromCapture(metric));
					if (!a_result.chipName.empty())
						result.chipName = a_result.chipName;
				}
				if (a_result.scheduledPasses)
					a_capture.passesPerSample = a_result.scheduledPasses;
				result.droppedRanges += a_result.droppedRanges;
				result.droppedTraceBytes += a_result.droppedTraceBytes;
				for (const auto& range : a_result.ranges) {
					RangeResult entry;
					entry.sample = a_capture.sample;
					entry.name = range.passName;
					entry.occurrence = range.occurrence;
					entry.values = range.values;
					result.rangeResults.push_back(std::move(entry));
				}
			}

			// Registration.
			nvperf::QueueTarget target;
			std::string deviceName;
			// Frames between arming and the first pass: every command buffer that executes in a pass must have been
			// recorded while armed, and the graph host records its epochs up to its frame slots ahead.
			std::uint64_t lead = 4;
			org::GraphHost* host = nullptr;  // the graph host, rebuilt at arming and disarming

			// Render thread.
			std::uint64_t frame = 0;
			std::uint64_t firstPassFrame = 0;
			std::uint64_t armFrame = 0;
			std::uint64_t armGeneration = 0;  // the host's BuildGeneration at arming
			std::uint64_t nextArmFrame = 0;   // a capture's next sample arms from this frame
			bool armed = false;               // ranges record while set
			bool draining = false;            // a capture ended while the profiler was still armed
		};
	}

	std::unique_ptr<Backend> MakeNvPerfVulkanBackend(const NativeVulkanDeviceInfo& a_info, org::GraphHost& a_host)
	{
		auto backend = std::make_unique<VulkanBackend>();
		backend->Register(a_info, a_host);
		return backend;
	}
}

#else

#	include "Features/RemoteControl/GpuCountersBackend.h"

namespace GpuCounters::detail
{
	std::unique_ptr<Backend> MakeNvPerfVulkanBackend(const NativeVulkanDeviceInfo&, org::GraphHost&)
	{
		return nullptr;
	}
}

#endif
