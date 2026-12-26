// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Vram/VramLedger.h"

#include "EnginePorts/Textures/EngineTextures.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Native/Native.h"
#include "Vram/Attribution.h"
#include "Vram/GraphMemory.h"
#include "Vram/OwnImages.h"
#include <BasicTelemetry/ProcessMemory.h>

#include "RenderGraph/RenderGraphRuntime.h"

#include <OpenRenderGraph/DeviceMemory.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/MemoryIntrospectionAPI.h>
#include <Render/RenderGraph/RenderGraph.h>
#include <Render/Runtime/IStatisticsService.h>
#include <Resources/MemoryGroup.h>
#include <Resources/Relocation.h>
#include <Resources/RelocationRecord.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>

namespace Vram
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		double MiB(std::uint64_t a_bytes) { return double(a_bytes) / (1024.0 * 1024.0); }

		std::int64_t Signed(std::uint64_t a_bytes) { return static_cast<std::int64_t>(a_bytes); }

		std::uint64_t Clamp(std::int64_t a_bytes) { return a_bytes > 0 ? static_cast<std::uint64_t>(a_bytes) : 0; }

		// ORG's part: its tracked resources, and its allocator's totals.
		struct GraphPart
		{
			std::vector<Row> rows;
			bool present = false;
			bool allocatorValid = false;
			std::uint64_t blockBytes = 0;
			std::uint64_t allocationBytes = 0;
			bool hasLedger = false;
			std::uint64_t ledgerBytes = 0;        // device-local vkAllocateMemory, exact (BasicRHI's live ledger)
			std::uint64_t ledgerSystemBytes = 0;  // the same ledger's system memory
			// Device-local memory no vkAllocateMemory shows, by what it is for: the driver's own report. Empty without it.
			std::vector<std::pair<std::string, std::uint64_t>> driver;
			std::uint64_t driverDeviceMemory = 0;  // the report's "device memory": every vkAllocateMemory on the device
		};

		// BasicRHI's live ledger: every vkAllocateMemory it made and has not freed, by site and memory kind. It is the one count of the
		// graph's device memory. Listed by site (not counted: the resources' rows count it).
		void ReadGraphLedger(GraphPart& a_part)
		{
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host)
				return;
			const auto live = org::host::Device(*host).LiveMemoryStats();
			if (!live.counted)
				return;
			a_part.hasLedger = true;
			static constexpr const char* kSites[] = { "root-constant pages", "preprocess pages", "descriptor heaps", "buffers", "textures", "heaps", "imports", "other" };
			static constexpr const char* kKinds[] = { "device-local", "ReBAR", "system memory" };
			static_assert(std::size(kSites) == static_cast<std::size_t>(LiveMemorySite::Count));
			static_assert(std::size(kKinds) == static_cast<std::size_t>(LiveMemoryKind::Count));
			for (std::size_t site = 0; site < std::size(kSites); ++site)
				for (std::size_t kind = 0; kind < std::size(kKinds); ++kind) {
					const auto bytes = live.bytes[site][kind];
					if (!bytes)
						continue;
					// Device-local and ReBAR memory are both in the device-local heap.
					const bool deviceLocal = kind != static_cast<std::size_t>(LiveMemoryKind::System);
					if (deviceLocal)
						a_part.ledgerBytes += bytes;
					else
						a_part.ledgerSystemBytes += bytes;
					Row row;
					row.name = fmt::format("BasicRHI {} ({})", kSites[site], kKinds[kind]);
					row.owner = "ORG/Device memory";
					row.type = "Device memory";
					row.source = "ORG";
					row.category = "ORG/Device memory";
					row.detail = fmt::format("{} allocations", live.allocations[site][kind]);
					row.bytes = bytes;
					row.deviceLocal = deviceLocal;
					row.flags = kRowNotCounted | kRowInternal;
					a_part.rows.push_back(std::move(row));
				}
		}

		/** @brief The images made with memory of their own: the ledger counts them, and no tracked resource does. */
		void AppendOwnImages(GraphPart& a_part)
		{
			auto images = OwnImages();
			std::ranges::move(RenderGraph::Engine::Native::OwnImages(), std::back_inserter(images));
			for (auto& image : images) {
				Row row;
				row.owner = OwnerFromResourceName(image.name);
				if (row.owner.empty())
					row.owner = OwnerFromD3DName(image.name);
				if (row.owner.empty()) {
					row.owner = "Unattributed/Own images";
					row.flags |= kRowUnattributed;
				}
				row.name = image.name.empty() ? "(unnamed image)" : std::move(image.name);
				row.detail = std::move(image.detail);
				row.type = "Texture";
				row.source = "ORG";
				row.category = "ORG/Committed texture";
				row.bytes = image.bytes;
				a_part.rows.push_back(std::move(row));
			}
		}

		/** @brief The driver's device memory report. Its "device memory" is the ledger's and that of others on the device, such as DLSS. */
		void ReadDriverReport(GraphPart& a_part)
		{
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host)
				return;
			const auto device = org::host::Device(*host);
			const auto objects = device.DriverObjectStats();
			if (!objects.memoryReport || !vkGetPhysicalDeviceMemoryProperties)
				return;
			VkPhysicalDeviceMemoryProperties memory{};
			vkGetPhysicalDeviceMemoryProperties(rhi::vulkan::get_physical_device(device), &memory);
			for (std::uint32_t i = 0; i < objects.reportEntries; ++i) {
				const auto& entry = objects.report[i];
				if (entry.heapIndex >= memory.memoryHeapCount || !(memory.memoryHeaps[entry.heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
					continue;
				if (std::string_view(entry.objectType) == "device memory")
					a_part.driverDeviceMemory += entry.bytes;
				else
					a_part.driver.emplace_back(fmt::format("{} ({})", entry.objectType, entry.count), entry.bytes);
			}
		}

		const char* ResourceTypeName(rhi::ResourceType a_type)
		{
			switch (a_type) {
			case rhi::ResourceType::Buffer:
				return "Buffer";
			case rhi::ResourceType::Texture1D:
			case rhi::ResourceType::Texture2D:
			case rhi::ResourceType::Texture3D:
				return "Texture";
			case rhi::ResourceType::AccelerationStructure:
				return "AccelStruct";
			default:
				return "Memory";
			}
		}

		GraphPart ReadGraph()
		{
			GraphPart part;
			auto* host = RenderGraphRuntime::Get().Host();
			auto* graph = host ? org::host::Graph(*host) : nullptr;
			if (!graph)
				return part;
			part.present = true;

			std::vector<org::memory::ResourceMemoryRecord> records;
			graph->GetMemorySnapshotProvider().BuildSnapshot(records);
			part.rows.reserve(records.size());
			for (const auto& record : records) {
				Row row;
				row.name = !record.resourceName.empty() ? record.resourceName :
				           !record.identifier.empty()   ? record.identifier :
				           !record.usage.empty()        ? fmt::format("{} {}", record.usage, record.resourceID) :
				                                          "Resource " + std::to_string(record.resourceID);
				row.type = ResourceTypeName(record.resourceType);
				row.source = "ORG";
				row.category = "ORG/" + row.type;
				row.bytes = record.bytes;
				row.uid = record.resourceID;
				row.deviceLocal = record.heapType != rhi::HeapType::Upload && record.heapType != rhi::HeapType::Readback &&
				                  record.heapType != rhi::HeapType::HostCached;
				if (record.width)
					row.detail = fmt::format("{}x{}x{} mips {} format {}", record.width, record.height, record.arraySize, record.mipLevels,
						static_cast<int>(record.format));

				const bool aliasPool = record.resourceID == 0 && record.usage == "RenderGraph alias pools";
				if (!record.owner.empty())
					row.owner = record.owner;
				else if (aliasPool)
					row.owner = "ORG/Alias pools";
				else
					row.owner = OwnerFromResourceName(record.resourceName);
				// CS features name graph resources the D3D11 way too ("SSGI::Radiance").
				if (row.owner.empty())
					row.owner = OwnerFromD3DName(record.resourceName);
				if (row.owner.empty()) {
					row.owner = "Unattributed/ORG";
					row.flags |= kRowUnattributed;
				}
				if (aliasPool)
					row.flags |= kRowInternal;
				if (!record.CountsTowardTotal())
					row.flags |= kRowAliased | kRowNotCounted;
				part.rows.push_back(std::move(row));
			}

			if (const auto* stats = graph->GetStatisticsService()) {
				const auto budget = stats->GetMemoryBudgetStats();
				part.allocatorValid = budget.valid;
				part.blockBytes = budget.localBlockBytes;
				part.allocationBytes = budget.localAllocationBytes;
			}
			return part;
		}

		/** @brief The heaps are BasicRHI's two segment groups: index 0 video memory, 1 system memory. Empty when BasicRHI cannot report. */
		std::vector<Heap> ReadHeaps()
		{
			const auto graph = GraphMemory::ReadHeaps();
			if (!graph.local.valid)
				return {};
			std::vector<Heap> heaps(2);
			for (std::uint32_t index = 0; index < 2; ++index) {
				const auto& segment = index == 0 ? graph.local : graph.system;
				auto& heap = heaps[index];
				heap.index = index;
				heap.deviceLocal = index == 0;
				heap.hasBudget = segment.valid;
				heap.size = segment.capacity ? segment.capacity : segment.budget;
				heap.usage = segment.usage;
				heap.budget = segment.budget;
				heap.usageAtBudget = segment.usageAtBudget;
			}
			return heaps;
		}

		/** @brief Whether ORG made the label for one of its memory groups ("[Mapped]", "scope [PerFrame]"): a tracked buffer's. */
		bool IsGroupLabel(std::string_view a_label)
		{
			for (std::size_t group = 0; group < org::memory::kMemoryGroups; ++group)
				if (a_label.ends_with(fmt::format("[{}]", org::MemoryGroupName(static_cast<org::MemoryGroup>(group)))))
					return true;
			return false;
		}

		/**
		 * @brief ORG's allocator by owner label, as rows. Host code that allocates outside ORG's tracked resources
		 * (org::memory::CreateAllocatedResource: texture streaming's windows) sets a label, and such a row counts: no tracked row has those
		 * bytes. ORG's memory groups label their buffers too, which are tracked: listed only. The unlabelled row is ORG's own memory,
		 * which the tracked rows and the "not tracked" residual already account for: listed only.
		 */
		void AppendAllocatorOwners(GraphPart& a_part)
		{
			for (const auto& owner : GraphMemory::ReadOwners()) {
				const bool counted = !owner.label.empty() && !IsGroupLabel(owner.label);
				for (const bool video : { true, false }) {
					const auto bytes = video ? owner.videoBytes : owner.systemBytes;
					if (!bytes)
						continue;
					Row row;
					row.owner = GraphMemory::OwnerPath(owner.label);
					row.name = fmt::format("{} ({} allocations{})", row.owner, owner.count, video ? "" : ", system memory");
					row.type = "Allocation";
					row.source = "ORG";
					row.category = "ORG/Allocator";
					row.bytes = bytes;
					row.deviceLocal = video;
					if (!video)
						row.heapIndex = 1;  // system memory (ReadHeaps); video rows go to heap 0 with ORG's other rows
					if (!video && owner.spilledBytes)
						row.detail = fmt::format("{:.1f} MB spilled from video memory", MiB(owner.spilledBytes));
					row.flags = counted ? 0u : (kRowNotCounted | kRowInternal);
					a_part.rows.push_back(std::move(row));
				}
			}
		}

		// From the driver's usage of the device-local heaps down to resources. Each total's children add up to it, with the part
		// nothing accounts for as an explicit residual.
		std::vector<Line> Reconcile(const Snapshot& a_snapshot, const GraphPart& a_graph)
		{
			std::uint64_t usage = 0;
			bool anyHeap = false, atBudget = false;
			for (const auto& heap : a_snapshot.heaps) {
				if (!heap.deviceLocal)
					continue;
				anyHeap = true;
				atBudget = atBudget || heap.usageAtBudget;
				usage += heap.usage;
			}

			std::uint64_t graphCounted = 0, graphAliasPools = 0;
			for (const auto& row : a_snapshot.rows) {
				if (!row.deviceLocal || (row.flags & kRowNotCounted))
					continue;
				graphCounted += row.bytes;
				if (row.flags & kRowInternal)
					graphAliasPools += row.bytes;
			}

			std::vector<Line> lines;
			std::uint64_t graphAllocated = graphCounted;
			std::uint64_t graphSlack = 0, graphOutside = 0, graphUntracked = 0;
			if (a_graph.allocatorValid) {
				graphSlack = Clamp(Signed(a_graph.blockBytes) - Signed(a_graph.allocationBytes));
				graphOutside = Clamp(Signed(graphCounted) - Signed(a_graph.allocationBytes));
				graphUntracked = Clamp(Signed(a_graph.allocationBytes) - Signed(graphCounted));
				graphAllocated = a_graph.blockBytes + graphOutside;
			}
			// The ledger is exact: what tracked resources and the allocator's slack leave of it is untracked.
			std::int64_t graphOver = 0;
			if (a_graph.hasLedger) {
				graphAllocated = a_graph.ledgerBytes;
				graphOutside = 0;
				const auto left = Signed(a_graph.ledgerBytes) - Signed(graphCounted) - Signed(graphSlack);
				graphUntracked = Clamp(left);
				graphOver = -left;
			}

			if (anyHeap)
				lines.push_back({ "Device-local heap usage (driver)", usage, Kind::Total, 0,
					atBudget ? "at the driver's budget: AMD reports no more than the budget, so the real usage may be higher" :
							   "VK_EXT_memory_budget's process-wide usage of the device-local heaps" });

			if (a_graph.present) {
				lines.push_back({ "ORG allocated", graphAllocated, Kind::Total, 1,
					a_graph.hasLedger      ? "every device-local vkAllocateMemory BasicRHI made and has not freed (its live ledger)" :
					a_graph.allocatorValid ? "its allocator's blocks, plus tracked resources outside them" :
											 "tracked resources (no allocator statistics)" });
				lines.push_back({ "ORG resources", graphCounted - graphAliasPools, Kind::Attributed, 2, {} });
				// Old backings of moved resources stay allocated until the GPU is done with them.
				const auto relocation = org::relocation::GetStats();
				if (relocation.awaitingRetirement)
					lines.push_back({ "Relocations awaiting retirement", relocation.awaitingRetirementBytes, Kind::Residual, 3,
						fmt::format("{} old backings of moved resources the GPU may still read; part of the line above", relocation.awaitingRetirement) });
				if (relocation.poisonKept)
					lines.push_back({ "Poisoned ranges kept", relocation.poisonKeptBytes, Kind::Residual, 3,
						fmt::format("{} freed allocations held after their poison fill (org.relocation_poison); part of the line above",
							relocation.poisonKept) });
				lines.push_back({ "ORG alias pools", graphAliasPools, Kind::Attributed, 2, "memory placed resources alias; they are listed but not counted" });
				if (a_graph.allocatorValid || a_graph.hasLedger) {
					if (a_graph.allocatorValid)
						lines.push_back({ "Allocator slack", graphSlack, Kind::Residual, 2, "free space in the allocator's blocks" });
					lines.push_back({ "Allocations not tracked", graphUntracked, Kind::Residual, 2,
						graphOver > 0     ? fmt::format("the rows above claim {:.1f} MB more than was allocated: some memory is counted twice", MiB(Clamp(graphOver))) :
						a_graph.hasLedger ? "device memory no resource claims (descriptor heaps, buffers made outside the graph); the list's ORG/Device memory rows give each site" :
											"allocator allocations without a tracked resource (descriptor heaps, scratch, ...)" });
					if (graphOutside)
						lines.push_back({ "Tracked outside the allocator", graphOutside, Kind::Attributed, 2, "committed resources" });
				}
			}

			if (anyHeap) {
				const std::int64_t opaque = Signed(usage) - Signed(graphAllocated);
				lines.push_back({ "Not accounted by ORG", Clamp(opaque), Kind::Opaque, 1,
					opaque < 0 ? fmt::format("ORG accounts for {:.1f} MB more than the driver reports", MiB(Clamp(-opaque))) :
								 "swapchain, pipelines, descriptor and query pools, the driver's own, other APIs in the process" });
				for (const auto& [what, bytes] : a_graph.driver)
					lines.push_back({ "Driver: " + what, bytes, Kind::Opaque, 2, "from the driver's device memory report; part of the line above" });
				if (a_graph.driverDeviceMemory) {
					std::int64_t rest = opaque;
					for (const auto& [what, bytes] : a_graph.driver)
						rest -= Signed(bytes);
					const std::int64_t others = Signed(a_graph.driverDeviceMemory) - Signed(graphAllocated);
					lines.push_back({ "Device memory of others", Clamp(others), Kind::Opaque, 2,
						"allocations on the device that BasicRHI did not make: the upscaler, frame generation, the swapchain; part of the line above" });
					lines.push_back({ "Outside the device", Clamp(rest - others), Kind::Opaque, 2,
						"the kernel counts it for the process and the device reports nothing: other devices in the process, the driver's own; part of the line above" });
				}
			}
			return lines;
		}

		// The same for the heaps that are not device-local: system memory the GPU reads (upload, readback and spilled memory).
		std::vector<Line> ReconcileNonLocal(const Snapshot& a_snapshot, const GraphPart& a_graph)
		{
			std::uint64_t usage = 0;
			bool anyHeap = false, atBudget = false;
			for (const auto& heap : a_snapshot.heaps) {
				if (heap.deviceLocal)
					continue;
				anyHeap = true;
				atBudget = atBudget || (heap.hasBudget && heap.usage >= heap.budget);
				usage += heap.usage;
			}
			std::uint64_t graphRows = 0;
			for (const auto& row : a_snapshot.rows) {
				if (row.deviceLocal || (row.flags & kRowNotCounted))
					continue;
				graphRows += row.bytes;
			}
			std::vector<Line> lines;
			if (!anyHeap)
				return lines;
			lines.push_back({ "System-memory heap usage (driver)", usage, Kind::Total, 0,
				atBudget ? "at or past the driver's budget for system memory the GPU maps" :
						   "VK_EXT_memory_budget's process-wide usage of the heaps that are not device-local" });
			std::uint64_t accounted = 0;
			if (a_graph.hasLedger) {
				accounted += a_graph.ledgerSystemBytes;
				lines.push_back({ "ORG allocated", a_graph.ledgerSystemBytes, Kind::Total, 1, "every system-memory vkAllocateMemory BasicRHI made and has not freed" });
				lines.push_back({ "ORG resources", graphRows, Kind::Attributed, 2, {} });
				lines.push_back({ "Allocations not tracked", Clamp(Signed(a_graph.ledgerSystemBytes) - Signed(graphRows)), Kind::Residual, 2, {} });
			} else if (graphRows) {
				accounted += graphRows;
				lines.push_back({ "ORG resources", graphRows, Kind::Attributed, 1, "tracked resources (no live ledger)" });
			}
			const std::int64_t opaque = Signed(usage) - Signed(accounted);
			lines.push_back({ "Not accounted by ORG", Clamp(opaque), Kind::Opaque, 1,
				opaque < 0 ? fmt::format("ORG accounts for {:.1f} MB more than the driver reports", MiB(Clamp(-opaque))) :
							 "the driver's own, other APIs in the process, memory spilled out of video memory" });
			return lines;
		}

		Snapshot Build()
		{
			Snapshot snapshot;
			snapshot.heaps = ReadHeaps();

			auto graph = ReadGraph();
			snapshot.hasGraph = graph.present;
			if (graph.present) {
				ReadGraphLedger(graph);
				if (graph.hasLedger)
					AppendOwnImages(graph);
				ReadDriverReport(graph);
				if (!snapshot.heaps.empty())
					AppendAllocatorOwners(graph);
			}

			// ORG's rows carry no heap index: its device-local memory goes to the largest device-local heap.
			std::uint32_t graphHeap = ~0u;
			std::uint64_t largest = 0;
			for (const auto& heap : snapshot.heaps)
				if (heap.deviceLocal && heap.size > largest) {
					largest = heap.size;
					graphHeap = heap.index;
				}
			for (auto& row : graph.rows) {
				if (row.deviceLocal)
					row.heapIndex = graphHeap;
				snapshot.rows.push_back(row);
			}

			for (const auto& row : snapshot.rows)
				if (!(row.flags & kRowNotCounted) && row.heapIndex < snapshot.heaps.size())
					snapshot.heaps[row.heapIndex].attributed += row.bytes;

			snapshot.reconciliation = Reconcile(snapshot, graph);
			snapshot.nonLocalReconciliation = ReconcileNonLocal(snapshot, graph);
			return snapshot;
		}

		std::mutex g_mutex;
		Snapshot g_snapshot;
		Clock::time_point g_built{};
		bool g_hasSnapshot = false;
	}

	Snapshot Current(double a_maxAgeSeconds)
	{
		std::lock_guard lock(g_mutex);
		const auto now = Clock::now();
		if (!g_hasSnapshot || std::chrono::duration<double>(now - g_built).count() >= a_maxAgeSeconds) {
			g_snapshot = Build();
			g_built = now;
			g_hasSnapshot = true;
		}
		return g_snapshot;
	}

	namespace
	{
		// ORG's relocation counters: moves, ignored moves by reason, retirements, owner records by class.
		nlohmann::json RelocationJson()
		{
			using namespace org::relocation;
			const auto stats = GetStats();
			nlohmann::json json;
			json["moved"] = stats.moved;
			json["movedBytes"] = stats.movedBytes;
			json["retired"] = stats.retired;
			json["retiredBytes"] = stats.retiredBytes;
			json["awaitingRetirement"] = stats.awaitingRetirement;
			json["awaitingRetirementBytes"] = stats.awaitingRetirementBytes;
			json["journalHead"] = stats.journalHead;
			json["stress"] = Service::Get().Stress();
			json["ignored"] = nlohmann::json::object();
			for (std::size_t i = 0; i < stats.ignored.size(); ++i)
				json["ignored"][IgnoreReasonName(static_cast<IgnoreReason>(i))] = stats.ignored[i];
			json["records"] = nlohmann::json::object();
			for (std::size_t i = 0; i < stats.records.size(); ++i)
				json["records"][ClassName(static_cast<Class>(i))] = { { "count", stats.records[i] }, { "bytes", stats.recordBytes[i] } };
			json["poison"] = { { "kept", stats.poisonKept }, { "keptBytes", stats.poisonKeptBytes } };
			// The memory groups with pools of their own. Only StaticTextures' blocks hold relocation sources and targets.
			json["memoryGroups"] = nlohmann::json::object();
			for (const auto group : { org::MemoryGroup::PerFrame, org::MemoryGroup::Mapped, org::MemoryGroup::MappedLarge, org::MemoryGroup::StaticTextures,
					 org::MemoryGroup::EngineTextures, org::MemoryGroup::PinnedBuffers }) {
				rhi::ma::Statistics groupStats{};
				if (org::memory::MemoryGroupStatistics(group, groupStats))
					json["memoryGroups"][org::MemoryGroupName(group)] = { { "blocks", groupStats.blockCount }, { "blockBytes", groupStats.blockBytes },
						{ "allocations", groupStats.allocationCount }, { "allocationBytes", groupStats.allocationBytes } };
			}
			return json;
		}

		/**
		 * @brief Every engine texture, oldest first, with what holds it. Its ORG rows are joined by uid: more than one is
		 * a retired backing still waiting for the GPU. The histogram counts textures by their holder counts. Most share the mode's
		 * usual count, and the rest are held by something more (a feature's binding, a kept list, a retired handle).
		 */
		nlohmann::json EngineTexturesJson(const Snapshot& a_snapshot)
		{
			namespace Textures = RenderGraph::Engine::Textures;
			nlohmann::json json;
			const auto stats = Textures::GetStats();
			json["active"] = Textures::Active();
			json["stats"] = { { "created", stats.created }, { "live", stats.live }, { "handles", stats.handles }, { "leftToEngine", stats.left },
				{ "failed", stats.failed } };

			std::unordered_map<std::uint64_t, std::pair<std::uint32_t, std::uint64_t>> graphRows;
			for (const auto& row : a_snapshot.rows)
				if (row.source == "ORG" && row.uid) {
					auto& [count, bytes] = graphRows[row.uid];
					++count;
					bytes += row.bytes;
				}

			auto live = Textures::Live();
			std::ranges::sort(live, [](const auto& a, const auto& b) { return a.ageSeconds > b.ageSeconds; });
			struct Bucket
			{
				std::uint32_t count = 0;
				std::uint64_t bytes = 0;
			};
			std::map<std::pair<long, long>, Bucket> byReferences;
			std::uint64_t totalBytes = 0;
			json["textures"] = nlohmann::json::array();
			for (const auto& texture : live) {
				const auto rows = graphRows.find(texture.resourceId);
				auto& bucket = byReferences[{ texture.recordReferences, texture.graphReferences }];
				++bucket.count;
				bucket.bytes += texture.bytes;
				totalBytes += texture.bytes;
				json["textures"].push_back({ { "name", texture.name }, { "uid", texture.resourceId }, { "bytes", texture.bytes },
					{ "ageSeconds", std::round(texture.ageSeconds * 10.0) / 10.0 }, { "recordRefs", texture.recordReferences },
					{ "graphRefs", texture.graphReferences }, { "orgRows", rows == graphRows.end() ? 0u : rows->second.first },
					{ "orgBytes", rows == graphRows.end() ? 0ull : rows->second.second }, { "width", texture.desc.Width }, { "height", texture.desc.Height },
					{ "depthOrArray", texture.desc.ArraySize }, { "mips", texture.desc.MipLevels }, { "format", static_cast<int>(texture.desc.Format) },
					{ "is3D", texture.dimension == D3D11_RESOURCE_DIMENSION_TEXTURE3D },
					{ "cube", (texture.desc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) != 0 } });
			}
			json["count"] = live.size();
			json["bytes"] = totalBytes;
			json["byReferences"] = nlohmann::json::array();
			for (const auto& [refs, bucket] : byReferences)
				json["byReferences"].push_back({ { "recordRefs", refs.first }, { "graphRefs", refs.second }, { "count", bucket.count }, { "bytes", bucket.bytes } });
			return json;
		}

		/** @brief The replaced graph versions something still holds, longest held first. */
		nlohmann::json HeldVersionsJson()
		{
			auto held = RenderGraph::Frame::Revision::HeldReplacedVersions();
			std::ranges::sort(held, [](const auto& a, const auto& b) { return a.framesHeld > b.framesHeld; });
			nlohmann::json json = nlohmann::json::array();
			for (const auto& version : held)
				json.push_back({ { "name", version.name }, { "bytes", version.bytes }, { "framesHeld", version.framesHeld }, { "references", version.references } });
			return json;
		}
	}

	std::uint64_t DeviceLocalUsage()
	{
		return GraphMemory::ReadHeaps().local.usage;
	}

	std::filesystem::path WriteJson(const std::filesystem::path& a_directory, std::string_view a_fileName)
	{
		const auto snapshot = Current(0.0);
		nlohmann::json json;
		for (const auto& heap : snapshot.heaps)
			json["heaps"].push_back({ { "index", heap.index }, { "deviceLocal", heap.deviceLocal }, { "size", heap.size }, { "usage", heap.usage },
				{ "budget", heap.budget },
				{ "attributed", heap.attributed }, { "usageAtBudget", heap.usageAtBudget } });
		for (const auto& line : snapshot.reconciliation)
			json["reconciliation"].push_back({ { "label", line.label }, { "bytes", line.bytes }, { "depth", line.depth },
				{ "kind", static_cast<int>(line.kind) }, { "note", line.note } });
		for (const auto& line : snapshot.nonLocalReconciliation)
			json["nonLocalReconciliation"].push_back({ { "label", line.label }, { "bytes", line.bytes }, { "depth", line.depth },
				{ "kind", static_cast<int>(line.kind) }, { "note", line.note } });
		// The kernel's figures for this process, which do not depend on the API: compare them with the heaps' usage.
		if (const auto gpu = basic_telemetry::process_memory::ReadGpu(); gpu.valid)
			json["kernel"] = { { "localUsage", gpu.localUsage }, { "localBudget", gpu.localBudget }, { "nonLocalUsage", gpu.nonLocalUsage },
				{ "nonLocalBudget", gpu.nonLocalBudget } };
		// The process's memory: private bytes count driver commit that is not in RAM; the working set is what is.
		if (const auto process = basic_telemetry::process_memory::ReadProcess(); process.valid)
			json["process"] = { { "privateBytes", process.privateBytes }, { "workingSet", process.workingSet }, { "peakWorkingSet", process.peakWorkingSet } };
		json["relocation"] = RelocationJson();
		json["engineTextures"] = EngineTexturesJson(snapshot);
		json["heldVersions"] = HeldVersionsJson();
		for (const auto& row : snapshot.rows)
			json["rows"].push_back({ { "name", row.name }, { "owner", row.owner }, { "type", row.type }, { "source", row.source },
				{ "detail", row.detail }, { "bytes", row.bytes }, { "uid", row.uid }, { "flags", row.flags }, { "deviceLocal", row.deviceLocal },
				{ "heap", row.heapIndex } });

		const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		auto path = a_directory / (a_fileName.empty() ? fmt::format("CommunityShaders-VRAM-{}.json", stamp) : std::string(a_fileName));
		std::ofstream file(path, std::ios::binary);
		if (!file)
			return {};
		file << json.dump(1, '\t', false, nlohmann::json::error_handler_t::replace);
		return file ? path : std::filesystem::path();
	}
}
