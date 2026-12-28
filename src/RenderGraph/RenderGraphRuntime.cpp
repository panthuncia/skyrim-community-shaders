// RenderGraphRuntime's setup: Initialize and its steps (the device, the graph host, its epochs and build manager, the shader compiler), and
// the runtime's state accessors.

#include <OpenRenderGraph/Host/EpochBuilds.h>
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <OpenRenderGraph/Host/HostFramePlacement.h>
#include <OpenRenderGraph/Host/HostOptions.h>
#include <OpenRenderGraph/Switches.h>
#include <Render/Capture/CommandLog.h>
#include <Render/RenderGraph/LateRecording.h>
#include <Render/RenderGraph/RenderGraphTypes.h>
#include <Render/Runtime/WaitOrder.h>
// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>
#include <rhi_memcheck.h>

#include "DxvkLoader.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/DeviceFeatures.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/SizeHistory.h"
#include "RenderGraph/GraphSwitches.h"
#include "RenderGraph/MemoryWait.h"
#include "RenderGraph/PassCapture.h"
#include "RenderGraph/ShaderHazards.h"
#include "RenderGraphRuntimeInternal.h"
#include "Scheduling/EngineJobs.h"
#include "Utils/CompiledShaders.h"

namespace
{
	// The loader BasicRHI's volk loaded. CS does not use volk's globals.
	PFN_vkGetInstanceProcAddr LoaderProcAddr()
	{
		static const auto s_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(::GetProcAddress(::LoadLibraryW(L"vulkan-1.dll"), "vkGetInstanceProcAddr"));
		return s_proc;
	}

	// Written once the device is described. Shader compiles read it on any thread.
	std::atomic<std::uint32_t> describedVendorId{ 0 };

	// The device's description for reports (Describe).
	std::mutex describedDeviceMutex;
	RenderGraphRuntime::DeviceDescription describedDevice;

	void SetDescribedDevice(RenderGraphRuntime::DeviceDescription a_description)
	{
		std::lock_guard lock(describedDeviceMutex);
		describedDevice = std::move(a_description);
	}

	/** @brief A Vulkan driver version as its vendor packs it on Windows: NVIDIA 10.8.8.6, Intel 18.14, the others Vulkan's packing. */
	std::string VulkanDriverText(std::uint32_t a_vendor, std::uint32_t a_driver)
	{
		return a_vendor == 0x10DE ? fmt::format("{}.{:02}", a_driver >> 22, (a_driver >> 14) & 0xFF) :
		       a_vendor == 0x8086 ? fmt::format("{}.{}", a_driver >> 14, a_driver & 0x3FFF) :
		                            fmt::format("{}.{}.{}", VK_API_VERSION_MAJOR(a_driver), VK_API_VERSION_MINOR(a_driver), VK_API_VERSION_PATCH(a_driver));
	}

	void DescribeVulkanDevice(const VkPhysicalDeviceProperties& a_properties, const char* a_backend)
	{
		RenderGraphRuntime::DeviceDescription description;
		description.backend = a_backend;
		description.name = a_properties.deviceName;
		description.vendorId = a_properties.vendorID;
		description.deviceId = a_properties.deviceID;
		description.driverVersion = a_properties.driverVersion;
		description.driver = VulkanDriverText(a_properties.vendorID, a_properties.driverVersion);
		description.apiVersion = a_properties.apiVersion;
		description.timestampPeriodNs = a_properties.limits.timestampPeriod;
		SetDescribedDevice(std::move(description));
	}
}

std::uint32_t RenderGraphRuntime::VendorId()
{
	return describedVendorId.load(std::memory_order_relaxed);
}

RenderGraphRuntime::DeviceDescription RenderGraphRuntime::Describe()
{
	std::lock_guard lock(describedDeviceMutex);
	return describedDevice;
}

namespace RenderGraph::RuntimeDetail
{
	void FaultIsFatal(std::string_view a_what)
	{
		RenderGraph::Fatal("the render graph",
			fmt::format("{}. Nothing else can draw the game, so it stops. Send CommunityShaders.log to the developers.", a_what));
	}
}

RenderGraphRuntime& RenderGraphRuntime::Get()
{
	static RenderGraphRuntime s_runtime;
	return s_runtime;
}

std::shared_ptr<org::Runtime> RenderGraphRuntime::CreateGraphRuntime(const rhi::DevicePtr& a_device)
{
	RenderGraph::InstallGraphSwitches();
	// Diagnostic: CS_ORG_ALIAS_LOG=1 logs every alias plan's placements, ranks and exclusions.
	if (Switches::Equals("CS_ORG_ALIAS_LOG", "1")) {
		auto settings = org::runtime::GetOpenRenderGraphSettings();
		settings.autoAliasEnableLogging = true;
		org::runtime::SetOpenRenderGraphSettings(settings);
	}
	// CS_ORG_PASS_STATISTICS=0: no pass timestamps and no readback of them. The statistics take this when the runtime below creates them.
	// On in every build: while the profiler is idle the kept recordings write no timestamps (FollowProfilerTimestamps), and the
	// performance overlay's pass graph needs them.
	const bool passStatistics = !Switches::Off("CS_ORG_PASS_STATISTICS");
	if (!passStatistics) {
		auto settings = org::runtime::GetOpenRenderGraphSettings();
		settings.collectPassStatistics = false;
		settings.collectPipelineStatistics = false;
		org::runtime::SetOpenRenderGraphSettings(settings);
		logger::info("[ORG] no pass timestamps (CS_ORG_PASS_STATISTICS=0)");
	}
	if (globals::profiler)
		globals::profiler->SetGraphGpuTimes(passStatistics);
	// The runtime's first run capacity. Its per-lease lists grow past it. ORG's tasks run on CS's executor.
	// A failure deep in ORG's services (an unmapped staging page, the uploader's thread stopping) is fatal.
	return org::Runtime::Create({ .device = a_device.Get(),
		.backend = RenderGraph::Backend::Active(),
		.slots = kRunCapacity,
		.tasks = RenderGraph::Frame::GraphTaskService(),
		.onError = RenderGraph::FatalHandler("ORG runtime") });
}

namespace
{
	[[noreturn]] void CouldNotStart(std::string_view a_reason)
	{
		FaultIsFatal(fmt::format("it could not start ({})", a_reason));
	}
}

void RenderGraphRuntime::Initialize()
{
	if (impl)
		return;
	// OMS's programs read CS's shader folder, backend, compiler and defines through it, before any program loads.
	RenderGraph::Programs::InstallEnvironment();
	org::capture::SetLogging(true);
	org::capture::SetStampSource([]() noexcept {
		const auto render = RenderGraph::Frame::SizeHistory::Render(), display = RenderGraph::Frame::SizeHistory::Display();
		return org::capture::Stamp{ globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0, render.width, render.height, display.width, display.height };
	});

	// The frame's epochs come from Drawcall Limit Fix's schedule. The runtime has no orders of its own.
	if (!frameConfigured)
		CouldNotStart("Drawcall Limit Fix did not configure the frame's epochs");
	auto state = std::make_unique<Impl>();
	DescribeDevice(state);
	MakeGraphHost(state);
	InstallHostCallbacks(state);
	ConfigureAsyncEpochs(state);
	MakeBuildManager(state);
	Activate(state);
#if defined(ORG_MODULE_SERVICES_HAS_DXC)
	StartShaderCompiler();
#endif
	RenderGraph::Engine::Native::OnShaderCompilerReady();
	IndirectCommandsFeatureInfo indirect{};
	if ((*impl->device)->QueryFeatureInfo(&indirect.header) == rhi::Result::Ok) {
		logger::info("[ORG] Indirect commands: generated commands {}, index buffer arguments {}, pipeline sets {} (up to {} pipelines)",
			indirect.constantArguments, indirect.indexBufferArguments, indirect.pipelineSets, indirect.maxPipelineSetCount);
	}
}

void RenderGraphRuntime::DescribeDevice(std::unique_ptr<Impl>& state)
{
	state->device = RenderGraph::Engine::Native::Device();
	if (!state->device || !*state->device)
		CouldNotStart("there is no BasicRHI device");
	if (RenderGraph::Backend::IsD3D12()) {
		// The vendor, for the shaders' workarounds (CS_GPU_AMD) and the reports, from BasicRHI's adapter description.
		AdapterFeatureInfo adapter{};
		if ((*state->device)->QueryFeatureInfo(&adapter.header) == rhi::Result::Ok) {
			describedVendorId.store(adapter.vendorId, std::memory_order_relaxed);
			DeviceDescription description;
			description.backend = "d3d12 (native)";
			description.name = adapter.name;
			description.vendorId = adapter.vendorId;
			description.deviceId = adapter.deviceId;
			const std::uint64_t driver = RenderGraph::Engine::Native::AdapterDriverVersion();
			description.driverVersion = driver;
			description.driver = fmt::format("{}.{}.{}.{}", driver >> 48, (driver >> 32) & 0xFFFF, (driver >> 16) & 0xFFFF, driver & 0xFFFF);
			description.dedicatedVideoMemory = adapter.dedicatedVideoMemory;
			SetDescribedDevice(std::move(description));
			logger::info("[RenderGraph] D3D12 device: {} (vendor {:#06x}, device {:#06x})", adapter.name, adapter.vendorId, adapter.deviceId);
		}
	} else if (const auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
				   LoaderProcAddr()(rhi::vulkan::get_instance(state->device->Get()), "vkGetPhysicalDeviceProperties"))) {
		VkPhysicalDeviceProperties properties{};
		getProperties(rhi::vulkan::get_physical_device(state->device->Get()), &properties);
		describedVendorId.store(properties.vendorID, std::memory_order_relaxed);
		DescribeVulkanDevice(properties, "vulkan (native)");
		logger::info("[RenderGraph] Vulkan device: {} (vendor {:#06x}, device {:#06x}), Vulkan {}.{}.{}", properties.deviceName, properties.vendorID,
			properties.deviceID, VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion), VK_API_VERSION_PATCH(properties.apiVersion));
	}
	RenderGraph::Engine::Native::Stage("render graph", "the graph host runs natively on BasicRHI's device (epochs submit directly)");
}

namespace
{
	/**
	* @brief The pool of the engine's static vertex and index buffers.
	* Objects lie in pages, and the pool's worker empties pages with many holes.
	*/
	std::shared_ptr<org::RangePool> MakeGeometryPool()
	{
		org::RangePool::Desc desc;
		desc.name = "Engine::Geometry";
		return org::RangePool::Create(std::move(desc));
	}
}

void RenderGraphRuntime::MakeGraphHost(std::unique_ptr<Impl>& state)
{
	try {
		// The compute queue's few passes overlap the depth passes, but on AMD the extra submissions and waits cost more than that gains.
		{
			const bool asyncCompute = Switches::On("CS_ORG_ASYNC_COMPUTE") || (VendorId() != 0x1002 && !Switches::Off("CS_ORG_ASYNC_COMPUTE"));
			auto settings = org::runtime::GetOpenRenderGraphSettings();
			settings.useAsyncCompute = asyncCompute;
			settings.passShuffleSeed = std::strtoull(Switches::Value("CS_ORG_SHUFFLE_PASSES").c_str(), nullptr, 10);
			settings.passOrder = org::runtime::PassOrder::ByLevel;
			// Memcheck's content checks look between passes: one pass per batch, and the compute queue's passes on the graphics queue.
			if (const auto* memcheck = rhi::memcheck::Active(); memcheck && memcheck->serial) {
				settings.useAsyncCompute = false;
				settings.onePassPerBatch = true;
				logger::info("[ORG] memcheck: one pass per batch, no async compute");
			}
			org::runtime::SetOpenRenderGraphSettings(settings);
			logger::info("[ORG] passes for the compute queue run on the {} queue", settings.useAsyncCompute ? "compute" : "graphics");
			logger::info("[ORG] passes run {}", settings.passOrder == org::runtime::PassOrder::ByLevel ? "by level" : "in authored order");
			if (settings.passShuffleSeed)
				logger::info("[ORG] passes that nothing orders are shuffled by seed {}", settings.passShuffleSeed);
		}
		org::HostDesc desc{};
		// Every epoch goes to BasicRHI's own queues, so nothing outside the graph shares them.
		desc.queueBoundary = { .entry = false, .exit = false };
		// Game frames in flight, for frame pacing and published copies. Every run takes its own run lease.
		desc.framesInFlight = kGameFramesInFlight;
		// No home states: the graph imports images exclusively, and its ledgers carry each image's layout between executions.
		desc.externalHomeStates = false;
		// Tickets record replayable recordings, which the revision-driven epochs need (their published copies are submitted again).
		// A live run also reuses its copy's kept recording while every pass revision holds.
		desc.reuseRecordings = true;
		// The commit runs on the render thread and the rest of the submission on a host thread.
		desc.submissionThread = true;
		logger::info("[ORG] epochs are finished on a submission thread");
		// Tickets queued together share queue submissions where they can.
		desc.mergeTicketSubmissions = true;
		// The group stays open while the GPU has enough queued anyway: fewer, longer submissions.
		desc.holdTicketSubmissions = true;
		// The seal queues on the submission thread after the frame's epochs. The present queues there too, and the
		// render thread waits only when the previous present is still queued.
		desc.queuedSeals = true;
		// The relocation batch waits for every queue, and every graph queue waits for the batch before the moves are adopted.
		desc.relocationFence = true;
		desc.queuedRelocations = true;
		// Uploads are recorded on the compute queue when that queue uses them first. A pass must declare every upload it reads.
		// An undeclared read can hang the GPU.
		desc.queueScopedUploads = true;
		// Only the frame values' scatter waits for their CPU signal (FrameValues::FrameWaitBuffer). Their readers follow the scatter
		// through the buffers they declare.
		desc.scopedFrameWait = true;
		// Stale alias placements are rebuilt off the render thread by the build manager, like other rebuilds.
		desc.reportStaleAliasPlacements = true;
		// The segments in frame order, from DCLF's schedule.
		desc.epochOrder = frameConfig.epochOrder;
		// The CS stages' epochs, where the frame reaches them (FrameAnchors.h).
		FrameAnchors::AddToFrame(desc.epochOrder);
		if (!desc.epochOrder.empty())
			logger::info("[ORG] epoch order: {}", fmt::format("{}", fmt::join(desc.epochOrder, ",")));
		// The runtime was made with the device, for its external client.
		state->graphRuntime = RenderGraph::Engine::Native::TakeGraphRuntime();
		if (!state->graphRuntime)
			CouldNotStart("no ORG runtime was made with the device");
		desc.runtime = state->graphRuntime;
		RenderGraph::InstallMemoryGate();
		state->host = std::make_unique<org::GraphHost>(std::move(desc));
		// The build manager makes every rebuild off the render thread and attaches it at a frame boundary.
		// An epoch with no graph is still built at its first submission.
		state->host->SetExplicitBuilds(true);
		// Whole-frame placement of graph transients (ORG_FRAME_PLACEMENT, 0 turns it off).
		// The host packs every epoch's transients over the frame instead of each graph packing its own.
		{
			auto placement = org::FramePlacementSettings::FromSwitches(true);
			// Fragment epochs (DCLF's) can run more than once a frame.
			// A resource that crosses their runs must span the whole epoch.
			for (const auto& entry : RenderGraph::Frame::Recipes::PositionedEpochs())
				if (entry.owner != RenderGraph::Frame::Recipes::Owner::Cs)
					placement.repeatedEpochs.push_back(entry.epoch);
			state->host->SetFramePlacement(std::move(placement));
		}
		state->geometry = MakeGeometryPool();
		// The sealed-write check: a write to a sealed (Static) resource stops development builds, as a mismatch does.
		org::relocation::SetSealedWriteHandler([](std::string_view a_message) {
			logger::error("[ORG] {}", a_message);
			if (RenderGraph::Frame::Driver::MismatchFatal())
				RenderGraph::Fatal("sealed write", fmt::format("{}. Development builds stop here (CS_ORG_MISMATCH_FATAL=0 logs it instead).", a_message));
		});
		// The wait-order check: a thread that waits for a later stage of the frame, or while it holds the sequencer, can close a circle.
		org::runtime::SetWaitOrderHooks({ &Scheduling::EngineJobs::BeforeRenderSafe, [](std::string_view a_message) {
											 logger::error("[ORG] wait order: {}", a_message);
											 if (RenderGraph::Frame::Driver::MismatchFatal())
												 RenderGraph::Fatal("wait order", fmt::format("{}. Development builds stop here (CS_ORG_MISMATCH_FATAL=0 logs it instead).", a_message));
										 } });
		// The frame-wait timeline, made before any build because packets bind it. DCLF's frame values need it.
		auto timeline = std::make_shared<rhi::TimelinePtr>();
		if ((*state->device)->CreateTimeline(*timeline, 0, "CS frame values") != rhi::Result::Ok || !*timeline)
			CouldNotStart("the frame-wait timeline could not be created");
		state->frameWaitTimeline = timeline;
		state->host->SetFrameWaitTimeline(std::move(timeline));
	} catch (const std::exception& e) {
		CouldNotStart(std::string("graph host creation failed: ") + e.what());
	}
}

void RenderGraphRuntime::InstallHostCallbacks(std::unique_ptr<Impl>& state)
{
	// CS_ORG_RECORDING_TIMESTAMPS also times the recordings kept across frames. Native stages are all kept recordings,
	// so without it they report nothing while GPU timings are collected.
	if (Switches::Equals("CS_ORG_RECORDING_TIMESTAMPS", "1") || Switches::EqualsNoCase("CS_ORG_RECORDING_TIMESTAMPS", "passes"))
		state->startupTimestampMode = org::RecordingTimestampMode::Passes;
	else if (Switches::EqualsNoCase("CS_ORG_RECORDING_TIMESTAMPS", "lists") ||
			 (!Switches::Equals("CS_ORG_RECORDING_TIMESTAMPS", "0") && GpuTimingSource::Collecting()))
		state->startupTimestampMode = org::RecordingTimestampMode::Lists;
	state->timestampModeForced = Switches::IsSet("CS_ORG_RECORDING_TIMESTAMPS");
	state->host->SetRecordingTimestampMode(state->startupTimestampMode);
	// ORG's shared pass-timing pools only while some timestamp mode is on (FollowProfilerTimestamps keeps them in step).
	if (state->graphRuntime)
		if (const auto& statistics = state->graphRuntime->Statistics())
			statistics->SetSharedTimestamps(state->startupTimestampMode != org::RecordingTimestampMode::Off);
	state->host->SetCompletedFrameCallback([self = state.get()](std::uint64_t a_frameNumber, const org::runtime::IStatisticsService& a_stats) {
		self->OnCompletedFrame(a_frameNumber, a_stats);
	});
	// Every submission up to a_submissions is done on the GPU, so pooled versions can go.
	// Runs on the host's thread with async epochs.
	state->host->SetRetiredCallback([self = state.get()](std::uint64_t a_submissions) {
		self->retiredSubmissions.store(a_submissions, std::memory_order_release);
		self->AdvanceGpuCompleted();
		// With CPU pipeline frames, a point retires only once its frames' signals did too.
		RenderGraph::Frame::Retirement::NoteGraphSubmissionsRetired(a_submissions);
	});
	// One epoch failed to build or prepare.
	state->host->SetEpochFailedCallback([this](const org::EpochFailure& a_failure) {
		OnEpochFailed(a_failure.epoch, a_failure.error);
	});
	// Every graph build pins the pipeline versions its recordings bind, so a shader reload never changes what a graph or a kept
	// recording binds. The revision that carries a reload's ShaderGeneration adopts the rebuilt graphs.
	RenderGraph::PipelineVersions::Attach(*state->host);
	RenderGraph::PipelineVersions::Install();
	// The frame anchors' passes, before any graph is built (so adding the extension rebuilds nothing).
	FrameAnchors::Attach(*state->host);
}

void RenderGraphRuntime::ConfigureAsyncEpochs(std::unique_ptr<Impl>& state)
{
	try {
		// The async epochs run in DCLF's frame order. Its revision-driven epochs need no live ticket: each submission carries
		// its revision's recording.
		std::vector<std::uint32_t> epochs = frameConfig.epochOrder;
		std::vector<std::uint32_t> revisionEpochs = frameConfig.revisionEpochs;
		// The frame anchors' epochs are live async epochs.
		FrameAnchors::AddToFrame(epochs);
		// The CS stages are revision-driven and recorded per description. Their entry barriers come from the ledgers at each submission.
		if (const auto segments = FrameAnchors::SegmentEpochs(); !segments.empty()) {
			revisionEpochs.insert(revisionEpochs.end(), segments.begin(), segments.end());
			// Each stage submission copies its staging run over the whole run (FrameAnchors' commit), so the host skips its clear.
			state->host->SetStagedEpochs(segments);
			// Stage transients go in the frame arena, each stage in its own reserved range, so alias plans repeat every frame.
			// In a shared arena another epoch would take their memory between frames, and every admission would plan again.
			RenderGraph::Frame::Transients::Install(*state->host);
			logger::info("[ORG] frame segments: epochs {} are revision-driven and open", fmt::format("{}", fmt::join(segments, ",")));
		}
		logger::info("[ORG] async epochs: {}; revision-driven: {}", fmt::format("{}", fmt::join(epochs, ",")), fmt::format("{}", fmt::join(revisionEpochs, ",")));
		// Passes recorded at execution go inline into the epoch's own list.
		state->host->SetInlineAtExecution(true);
		logger::info(
			"[ORG] every epoch submits directly, and passes recorded at execution are recorded "
			"inline into their epoch's command list");
		// The late batches are recorded on late recording workers: every late pass opts in. The runners share the frame-critical
		// lanes with DCLF's culls and sorts, so they leave at least one of them free. Two where there is room, so a frame's jobs
		// rarely queue behind one another.
		const std::uint32_t frameLanes = RenderGraph::Frame::SharedExecutor().FrameJobs();
		const std::uint32_t workers = std::clamp<std::uint32_t>(frameLanes > 1 ? frameLanes - 1 : 1u, 1u, 2u);
		state->host->SetLateRecordingConcurrency(workers);
		state->host->SetLateRecording(org::GraphHost::LateRecording::Worker);
		// A batch recorded on the render thread or at its submission is a defect. It stops the game where a frame mismatch does
		// (Driver::MismatchFatal), unless CS_ORG_LATE_RECORD_STRICT=0.
		const bool strict = RenderGraph::Frame::Driver::MismatchFatal() && !Switches::Off("CS_ORG_LATE_RECORD_STRICT");
		org::SetLateRecordingStrict(strict ? +[](std::string_view a_what) { RenderGraph::Fatal("late recording", a_what); } : nullptr);
		logger::info("[ORG] late batches are recorded on {} late recording worker(s){}", workers,
			strict ? "; a batch recorded elsewhere is fatal (CS_ORG_LATE_RECORD_STRICT)" : "");
		state->host->SetAsyncEpochs(std::move(epochs), std::move(revisionEpochs));
		logger::info("[ORG] Async epochs: each epoch is prepared and recorded ahead on the graph host's thread; the render thread submits (the fragment sources' from their fragments)");
	} catch (const std::exception& e) {
		CouldNotStart(std::string("async epochs unavailable: ") + e.what());
	}
}

void RenderGraphRuntime::MakeBuildManager(std::unique_ptr<Impl>& state)
{
	// Fragment sources' epochs build on the build manager's lane like the others, their first builds too. They are staged, and
	// attach with the fragment recorded on them at a Begin (Frame::Revision::RegisterFragmentSource).
	RenderGraph::BuildManager::Desc builds{};
	builds.host = state->host.get();
	for (const auto fragmentSegment : RenderGraph::Frame::Revision::FragmentSegments())
		if (fragmentSegment < static_cast<std::uint32_t>(Segment::Count)) {
			const auto epoch = EpochOf(static_cast<Segment>(fragmentSegment));
			if (std::ranges::find(builds.laneOnly, epoch) == builds.laneOnly.end())
				builds.laneOnly.push_back(epoch);
		}
	// A finished stage build is staged and recorded on the host's thread, then switched in whole at a frame boundary, so it never blanks a stage.
	builds.staged = FrameAnchors::SegmentEpochs();
	for (const auto epoch : builds.laneOnly)
		if (std::ranges::find(builds.staged, epoch) == builds.staged.end())
			builds.staged.push_back(epoch);
	builds.label = [](std::uint32_t a_epoch) -> std::string {
		return a_epoch < static_cast<std::uint32_t>(Segment::Count) ? std::string(Impl::SegmentLabel(static_cast<Segment>(a_epoch))) :
		                                                              fmt::format("epoch {}", a_epoch);
	};
	// The frame anchors report their own failed builds, with the clients in them.
	builds.onFailed = [this](std::uint32_t a_epoch, bool, const std::string& a_error) {
		if (!FrameAnchors::NamesOf(a_epoch))
			OnEpochFailed(a_epoch, a_error);
	};
	state->builds = RenderGraph::MakeBuildManager(std::move(builds));
}

void RenderGraphRuntime::Activate(std::unique_ptr<Impl>& state)
{
	impl = std::move(state);
	impl->CheckUploadQueue();
	logger::info("[ORG] Render graph runs natively on BasicRHI's {} device; submissions go to its queues directly",
		RenderGraph::Backend::Name(RenderGraph::Backend::Active()));
	// Nsight Perf's Vulkan backend on the native device: frame boundaries under the native queue lock, the graph's passes as ranges.
	if (NativeVulkanDeviceInfo nativeDevice{}; RenderGraph::Engine::Native::DescribeVulkanDevice(nativeDevice))
		GpuCounters::RegisterVulkanDevice(nativeDevice, *impl->host);
	else
		logger::info("[GpuCounters] D3D12: no hardware counters (the Vulkan backend records into Vulkan command buffers)");
}

#if defined(ORG_MODULE_SERVICES_HAS_DXC)
void RenderGraphRuntime::StartShaderCompiler()
{
	// Load DXC from CS's runtime DLLs, not by name. Another dxcompiler.dll without SPIR-V may already be loaded.
	const std::filesystem::path compilerDirectory = DxvkLoader::GetRuntimeDir();
	impl->shaderCompiler = std::make_unique<org::services::ShaderCompiler>(std::filesystem::path{}, compilerDirectory, Util::SharedShaderStore());
	// Compiles are long CPU work: the background arena. DCLF points it at its build pump once it compiles stages.
	impl->shaderCompiler->Configure([](org::services::ServiceTask a_task) {
		return RenderGraph::Frame::Detach(RenderGraph::Frame::Executor::Background, "ORG shader compile", std::move(a_task));
	});
	{
		org::services::ShaderCompiler::Inspector check;
#	if defined(CS_SHADER_CHECK)
		check = RenderGraph::MakeShaderHazardCheck(*impl->shaderCompiler);
#	endif
		check = RenderGraph::PassCapture::Inspect(std::move(check));
		check = Util::CompiledShaders::Inspect(std::move(check));
		if (check)
			impl->shaderCompiler->Inspect(std::move(check));
	}
	// A reload means files may have changed, so the store must read them again. This listener also runs after a publish, which changes no files.
	PipelineRegistry()->AddListener([sourcesGeneration = PipelineRegistry()->SourcesGeneration()]() mutable {
		const auto current = PipelineRegistry()->SourcesGeneration();
		if (current == sourcesGeneration)
			return;
		sourcesGeneration = current;
		Util::BeginShaderStoreGeneration();
	});
	if (!impl->shaderCompiler->Available())
		CouldNotStart(fmt::format("dxcompiler.dll could not be loaded from {}", compilerDirectory.string()));
}
#endif

RenderGraphRuntime::~RenderGraphRuntime()
{
	// Static destruction at process exit: the driver may already be gone, so no Vulkan
	// call is safe. Leak the graph state instead of tearing it down.
	if (impl) {
		(void)impl->host.release();
		(void)impl.release();
	}
}

bool RenderGraphRuntime::IsActive() const
{
	return impl && impl->host;
}

org::GraphHost* RenderGraphRuntime::Host()
{
	return IsActive() ? impl->host.get() : nullptr;
}

void RenderGraphRuntime::JoinLateRecording()
{
	if (auto* host = Host())
		host->JoinLateRecording();
}

org::RangePool* RenderGraphRuntime::GeometryPool()
{
	return IsActive() ? impl->geometry.get() : nullptr;
}

RenderGraph::BuildManager* RenderGraphRuntime::Builds()
{
	return impl ? impl->builds.get() : nullptr;
}

void RenderGraphRuntime::ConfigureFrame(FrameConfig a_config)
{
	auto& runtime = Get();
	runtime.frameConfig = std::move(a_config);
	runtime.frameConfigured = true;
}
