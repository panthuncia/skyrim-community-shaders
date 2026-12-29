// The capture's memory and device sections: memory.json (the process's, the machine's and the GPU's memory, from the kernel and
// from every allocator that reports), memory-owners.json and address-space.csv (who holds the process's memory, Memory/AddressSpace.h), vram.json, the streamed textures, the
// holder table, the driver files (BasicRHI's driver objects, the driver's memory report and the live memory CSVs) and environment.json's
// device section.
// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "SectionsInternal.h"

#include "Diagnostics/Memory/AddressSpace.h"
#include "Diagnostics/Memory/HeapProfile.h"
#include "Globals.h"
#include "RenderGraph/Backend.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Snapshot/Holders.h"
#include "TextureStreaming/Streamer.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"
#include "Utils/SystemInfo.h"
#include "Vram/GraphMemory.h"
#include "Vram/Target.h"
#include "Vram/VramLedger.h"

#include <BasicTelemetry/ProcessMemory.h>
#include <OpenRenderGraph/Host/HostAccess.h>

#include <dxgi1_6.h>

#include <algorithm>
#include <optional>

namespace Diagnostics::Sections
{
	namespace
	{
		constexpr double kMiB = 1024.0 * 1024.0;

		/** @brief The graph device, null without the graph. */
		std::optional<rhi::Device> GraphDevice()
		{
			auto& runtime = RenderGraphRuntime::Get();
			auto* host = runtime.IsActive() ? runtime.Host() : nullptr;
			if (!host)
				return std::nullopt;
			return org::host::Device(*host);
		}

		json LedgerJson(const LiveMemoryFeatureInfo& a_live)
		{
			static constexpr const char* kSites[] = { "root-constant pages", "preprocess pages", "descriptor heaps", "buffers", "textures", "heaps", "imports", "other" };
			static constexpr const char* kKinds[] = { "device-local", "ReBAR", "system" };
			static_assert(std::size(kSites) == static_cast<std::size_t>(LiveMemorySite::Count));
			static_assert(std::size(kKinds) == static_cast<std::size_t>(LiveMemoryKind::Count));
			json ledger = json::array();
			for (std::size_t site = 0; site < std::size(kSites); ++site)
				for (std::size_t kind = 0; kind < std::size(kKinds); ++kind)
					if (a_live.allocations[site][kind])
						ledger.push_back({ { "site", kSites[site] }, { "kind", kKinds[kind] }, { "allocations", a_live.allocations[site][kind] },
							{ "bytes", a_live.bytes[site][kind] } });
			return ledger;
		}

		/** @brief The process's, the machine's and the GPU's memory now, from the kernel and every allocator that reports. Any thread. */
		std::string MemoryJson(Luid a_adapter)
		{
			using namespace basic_telemetry::process_memory;
			json j;
			const auto process = ReadProcess();
			const auto system = ReadSystem();
			const auto gpu = ReadGpu(a_adapter.low, a_adapter.high);
			j["summary"] = { { "note",
								 "MB. vram: this process's video memory as the kernel counts it; sharedGpu: system memory the GPU maps for it; private: "
								 "the process's commit charge (RAM and page file, sharedGpu included); workingSet: its pages in RAM now" },
				{ "vramMB", gpu.localUsage / kMiB }, { "vramBudgetMB", gpu.localBudget / kMiB }, { "sharedGpuMB", gpu.nonLocalUsage / kMiB },
				{ "sharedGpuBudgetMB", gpu.nonLocalBudget / kMiB }, { "privateMB", process.privateBytes / kMiB }, { "workingSetMB", process.workingSet / kMiB },
				{ "ramAvailableMB", system.ramAvailable / kMiB }, { "commitAvailableMB", system.commitAvailable / kMiB } };
			if (process.valid)
				j["process"] = { { "workingSet", process.workingSet }, { "peakWorkingSet", process.peakWorkingSet }, { "privateBytes", process.privateBytes },
					{ "pagefileUsage", process.pagefileUsage }, { "peakPagefileUsage", process.peakPagefileUsage }, { "pageFaults", process.pageFaults } };
			if (system.valid)
				j["system"] = { { "memoryLoadPercent", system.memoryLoad }, { "ramTotal", system.ramTotal }, { "ramAvailable", system.ramAvailable },
					{ "commitLimit", system.commitLimit }, { "commitAvailable", system.commitAvailable }, { "virtualTotal", system.virtualTotal },
					{ "virtualAvailable", system.virtualAvailable } };
			if (gpu.valid)
				j["kernelGpu"] = { { "luid", fmt::format("{:08X}:{:08X}", static_cast<std::uint32_t>(gpu.luidHigh), gpu.luidLow) }, { "localUsage", gpu.localUsage },
					{ "localBudget", gpu.localBudget }, { "localReservation", gpu.localReservation }, { "localAvailable", gpu.localAvailable },
					{ "nonLocalUsage", gpu.nonLocalUsage }, { "nonLocalBudget", gpu.nonLocalBudget }, { "nonLocalReservation", gpu.nonLocalReservation },
					{ "nonLocalAvailable", gpu.nonLocalAvailable } };
			else
				j["kernelGpu"] = "unavailable: D3DKMTQueryVideoMemoryInfo did not answer";
			// BasicRHI's segment groups (the graph device's budget query) and its live ledger.
			const auto org = Vram::GraphMemory::ReadHeaps();
			const auto segment = [](const Vram::GraphMemory::Segment& a_segment) {
				return json{ { "capacity", a_segment.capacity }, { "usage", a_segment.usage }, { "budget", a_segment.budget }, { "usageAtBudget", a_segment.usageAtBudget },
					{ "allocatorBlocks", a_segment.allocatorBlocks }, { "allocatorUsed", a_segment.allocatorUsed } };
			};
			if (org.local.valid)
				j["graphDevice"] = { { "local", segment(org.local) }, { "system", segment(org.system) } };
			if (const auto device = GraphDevice()) {
				const auto live = device->LiveMemoryStats();
				if (live.counted)
					j["basicRhiLedger"] = LedgerJson(live);
			}
			return Capture::JsonText(j);
		}

		/** @brief The budget, the target and what the streaming controller made of them at its last tick. Any thread. */
		std::string StreamingJson()
		{
			const auto stats = TextureStreaming::GetStats();
			const auto settings = TextureStreaming::GetSettings();
			json j;
			j["note"] =
				"Bytes, as of the controller's last tick. budget: the driver's; target: the most the process may use; used: what it uses, free space in "
				"memory blocks included; other: of that, what is not windows, smoothed; allowance: what the windows are fitted to; pull-back: mips held back";
			j["memory"] = { { "card", stats.cardBytes }, { "driverBudget", stats.driverBudgetBytes }, { "budget", stats.budgetBytes }, { "target", stats.targetBytes },
				{ "targetPercent", Vram::Target().Percent() }, { "overTarget", Vram::Target().Over() }, { "used", stats.usedBytes }, { "inSystemMemory", stats.overflowBytes },
				{ "other", stats.otherBytes }, { "outsideAllocators", stats.outsideBytes }, { "cellsReleasing", Vram::Target().Releasing() } };
			j["windows"] = { { "allowance", stats.allowanceBytes }, { "resident", stats.residentBytes }, { "wanted", stats.wantedBytes }, { "wantedOnScreen", stats.visibleBytes },
				{ "full", stats.fullBytes }, { "distancePullback", stats.distancePullback }, { "onScreenPullback", stats.visiblePullback } };
			j["textures"] = { { "streamed", stats.textures }, { "withWindow", stats.withWindow }, { "pinned", stats.pinned },
				{ "upgrades", stats.upgrades }, { "downgrades", stats.downgrades }, { "pressureDowngrades", stats.pressureDowngrades }, { "failed", stats.loadFailures },
				{ "leftToTheEngine", stats.passedThrough } };
			j["settings"] = { { "distance", settings.distance }, { "feedback", settings.feedback }, { "budgetMB", settings.budgetMB }, { "rateMB", settings.rateMB },
				{ "onScreenOffset", settings.visibleOffset } };
			return Capture::JsonText(j);
		}

		/** @brief end/'s driver-memory.json and BasicRHI's live memory CSVs, each noted. Render thread. */
		void WriteDriverFiles(Capture::Context& a_context)
		{
			const auto device = GraphDevice();
			if (!device) {
				a_context.Note("end/driver-memory.json", "skipped: no render graph device");
				a_context.Note("end/live-memory.csv", "skipped: no render graph device");
				return;
			}
			json j;
			j["backend"] = RenderGraph::Backend::Name(RenderGraph::Backend::Active());
			const auto objects = device->DriverObjectStats();
			if (objects.counted)
				j["objects"] = { { "pipelines", objects.pipelines }, { "commandPools", objects.commandPools }, { "commandBuffers", objects.commandBuffers },
					{ "queryPools", objects.queryPools }, { "queries", objects.queries } };
			else
				j["objects"] = "not counted by this backend";
			std::string reportNote;
			if (objects.memoryReport) {
				json report = json::array();
				for (std::uint32_t i = 0; i < objects.reportEntries && i < DriverObjectsFeatureInfo::kMaxReportEntries; ++i) {
					const auto& entry = objects.report[i];
					report.push_back({ { "objectType", entry.objectType }, { "heap", entry.heapIndex }, { "count", entry.count }, { "bytes", entry.bytes } });
				}
				j["deviceMemoryReport"] = std::move(report);
				if (objects.reportEntriesLeftOut)
					j["deviceMemoryReportLeftOut"] = objects.reportEntriesLeftOut;
				reportNote = "ok";
			} else if (RenderGraph::Backend::IsD3D12())
				reportNote = "skipped: D3D12 has no device memory report";
			else
				reportNote = "skipped: the device has no VK_EXT_device_memory_report, or BASICRHI_DEVICE_MEMORY_REPORT=0 turned it off";
			j["deviceMemoryReportState"] = reportNote;
			const auto answer = a_context.Expect("end/driver-memory.json");
			answer->File("end/driver-memory.json", Capture::JsonText(j));
			answer->Done();
			a_context.Note("end/driver-memory.json/deviceMemoryReport", reportNote);

			const auto csv = a_context.Folder("end") / "live-memory.csv";
			const auto result = device->WriteLiveMemoryCsv(Util::PathHelpers::ToUtf8(csv).c_str());
			if (result == rhi::Result::Ok)
				a_context.Note("end/live-memory.csv", "ok (and live-memory.csv.resources.csv)");
			else if (result == rhi::Result::Unsupported)
				a_context.Note("end/live-memory.csv", "skipped: the backend writes no live memory files");
			else
				a_context.Note("end/live-memory.csv", "failed: BasicRHI could not write the files");
		}

		/** @brief memory.json at the window's start and end, and address-space.csv at its start. OwnedMemory writes the one of the end. */
		class ProcessMemory final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override { Take(a_context, "start"); }
			void End(Capture::Context& a_context) override { Take(a_context, "end"); }

		private:
			static void Take(Capture::Context& a_context, std::string a_label)
			{
				a_context.RunOn(Capture::Thread::Worker, a_label + "/memory.json",
					[a_label, adapter = GameAdapter()](Capture::Answer& a_answer) { a_answer.File(a_label + "/memory.json", MemoryJson(adapter)); });
				if (a_label == "start")
					a_context.RunOn(Capture::Thread::Worker, "start/address-space.csv",
						[](Capture::Answer& a_answer) { a_answer.File("start/address-space.csv", Memory::AddressSpaceCsv(Memory::WalkAddressSpace(false))); });
			}
		};

		/**
		 * @brief end/memory-owners.json, end/address-space.csv and, with its switch, end/memory-profile.tsv: who holds the process's memory. After
		 * the window, since summing Windows' heaps holds up the threads that allocate.
		 */
		class OwnedMemory final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override
			{
				a_context.RunOn(Capture::Thread::Worker, "end/memory-owners.json", [](Capture::Answer& a_answer) {
					const auto space = Memory::WalkAddressSpace(true);
					a_answer.File("end/memory-owners.json", Memory::OwnersJson(space, Memory::SumHeaps()));
					a_answer.File("end/address-space.csv", Memory::AddressSpaceCsv(space));
					if (Memory::Profile::On())
						a_answer.File("end/memory-profile.tsv", Memory::Profile::Tsv());
				});
			}
		};

		/** @brief texture-streaming.json and .tsv: the controller's figures and every streamed texture, at the window's start and end. */
		class StreamedTextures final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override { Take(a_context, "start", "a capture began"); }
			void End(Capture::Context& a_context) override { Take(a_context, "end", "a capture ended"); }

		private:
			// The log gets the memory report with each: it is written before the answer, so before the capture copies the log.
			static void Take(Capture::Context& a_context, const std::string& a_label, const char* a_report)
			{
				const auto name = a_label + "/texture-streaming";
				const auto answer = a_context.Expect(name);
				const auto done = [answer, name](std::size_t) {
					try {
						answer->File(name + ".json", StreamingJson(), name);
					} catch (const std::exception& e) {
						answer->Note(name, fmt::format("failed: {}", e.what()));
					}
					answer->Done();
				};
				const bool asked = TextureStreaming::RequestDump(a_context.Folder(a_label) / "texture-streaming.tsv", done, a_report);
				if (!asked) {
					answer->Note(name, "skipped: no texture is streamed this session");
					answer->Done();
				}
			}
		};

		/** @brief vram.json at the window's start and end. */
		class VideoMemory final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override { Take(a_context, "start"); }
			void End(Capture::Context& a_context) override { Take(a_context, "end"); }

		private:
			static void Take(Capture::Context& a_context, const std::string& a_label)
			{
				const auto name = a_label + "/vram";
				a_context.RunOn(Capture::Thread::Render, name, [a_label, name](Capture::Answer& a_answer) { a_answer.File(a_label + "/vram.json", Vram::JsonText(), name); });
			}
		};

		/** @brief holders.json: the holder table, counted on each side over the frames after the window's start and end. */
		class HolderTable final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override { Take(a_context, "start"); }
			void End(Capture::Context& a_context) override { Take(a_context, "end"); }
			bool Poll(Capture::Context& a_context) override
			{
				const bool written = Snapshot::Holders::CensusWritten();
				if (!written && a_context.LastPoll())
					a_context.Note("end/holders.json", "timed out: the holder census was not written");
				return written || a_context.LastPoll();
			}

		private:
			static void Take(Capture::Context& a_context, const char* a_label)
			{
				Snapshot::Holders::RequestCensus(a_context.Folder(a_label) / "holders.json", a_context.Hold());
			}
		};

		class DriverFiles final : public Capture::Contributor
		{
		public:
			void Begin(Capture::Context& a_context) override { WriteDriverFiles(a_context); }
		};
	}

	Luid GameAdapter()
	{
		const auto luid = RenderGraph::Engine::Native::AdapterLuid();
		return { static_cast<std::uint32_t>(luid), static_cast<std::int32_t>(luid >> 32) };
	}

	void RegisterMemory()
	{
		Capture::Register({ .name = "memory" }, std::make_unique<ProcessMemory>());
		Capture::Register({ .name = "memory owners", .stage = Capture::Stage::Finish }, std::make_unique<OwnedMemory>());
		Capture::Register({ .name = "texture-streaming" }, std::make_unique<StreamedTextures>());
		Capture::Register({ .name = "vram" }, std::make_unique<VideoMemory>());
		Capture::Register({ .name = "holders" }, std::make_unique<HolderTable>());
		Capture::Register({ .name = "driver files", .stage = Capture::Stage::Finish }, std::make_unique<DriverFiles>());
	}

	json DeviceJson()
	{
		json j;
		const auto [low, high] = GameAdapter();
		winrt::com_ptr<IDXGIFactory4> factory;
		winrt::com_ptr<IDXGIAdapter1> adapter;
		if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))) && SUCCEEDED(factory->EnumAdapterByLuid({ low, high }, IID_PPV_ARGS(adapter.put())))) {
			DXGI_ADAPTER_DESC1 desc{};
			if (SUCCEEDED(adapter->GetDesc1(&desc))) {
				LARGE_INTEGER umd{};
				const bool hasUmd = SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd));
				j["dxgiAdapter"] = { { "description", Util::PathHelpers::ToUtf8(std::filesystem::path(desc.Description)) }, { "vendorId", desc.VendorId },
					{ "deviceId", desc.DeviceId }, { "subSysId", desc.SubSysId }, { "revision", desc.Revision }, { "dedicatedVideoMemory", desc.DedicatedVideoMemory },
					{ "dedicatedSystemMemory", desc.DedicatedSystemMemory }, { "sharedSystemMemory", desc.SharedSystemMemory },
					{ "luid", fmt::format("{:08X}:{:08X}", static_cast<std::uint32_t>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart) },
					{ "umdVersion", hasUmd ? fmt::format("{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart)) : std::string() } };
			}
		}
		const auto graph = RenderGraphRuntime::Describe();
		if (!graph.backend.empty())
			j["graphDevice"] = { { "backend", graph.backend }, { "name", graph.name }, { "vendorId", graph.vendorId }, { "deviceId", graph.deviceId },
				{ "driverVersion", graph.driverVersion }, { "driver", graph.driver }, { "apiVersion", graph.apiVersion },
				{ "timestampPeriodNs", graph.timestampPeriodNs }, { "dedicatedVideoMemory", graph.dedicatedVideoMemory },
				{ "gpuMsPerTick", RenderGraphRuntime::Get().GpuMillisecondsPerTick() } };
		j["cpu"] = Util::SystemInfo::CpuName();
		const auto window = Util::SystemInfo::WindowOutputOf(RenderGraph::Engine::Native::Window(), RenderGraph::Engine::Native::AdapterLuid());
		j["windowOutput"] = { { "output", window.output }, { "adapter", window.adapter }, { "onGameAdapter", window.onGameAdapter },
			{ "gameAdapterOutputs", window.gameAdapterOutputs } };
		j["nativeBackend"] = RenderGraph::Backend::Name(RenderGraph::Backend::Active());
		return j;
	}
}
