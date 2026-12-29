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
#include <Resources/MemoryGroup.h>
#include <Resources/Relocation.h>
#include <Resources/RelocationRecord.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <unordered_map>

namespace Vram
{
	namespace
	{
		// HeapsOf's two entries.
		constexpr std::uint32_t kVideoHeap = 0;
		constexpr std::uint32_t kSystemHeap = 1;

		double MiB(std::uint64_t a_bytes) { return double(a_bytes) / (1024.0 * 1024.0); }

		std::int64_t Signed(std::uint64_t a_bytes) { return static_cast<std::int64_t>(a_bytes); }

		std::uint64_t Clamp(std::int64_t a_bytes) { return a_bytes > 0 ? static_cast<std::uint64_t>(a_bytes) : 0; }

		/** @brief ORG's tracked resources, and the device's totals. */
		struct GraphPart
		{
			std::vector<Row> rows;
			std::uint64_t slack = 0;              // free space in the allocator's device-local blocks
			std::uint64_t ledgerBytes = 0;        // device-local vkAllocateMemory, exact (BasicRHI's live ledger)
			std::uint64_t ledgerSystemBytes = 0;  // the same ledger's system memory
			std::vector<std::pair<std::string, std::uint64_t>> driver;  // device-local memory no vkAllocateMemory shows, from the driver's report
			std::uint64_t driverDeviceMemory = 0;  // the report's "device memory": every vkAllocateMemory on the device
		};

		// BasicRHI's live ledger: every vkAllocateMemory not freed, by site and kind. Its rows are not counted, as the resources' rows are.
		void ReadGraphLedger(GraphPart& a_part, rhi::Device a_device)
		{
			const auto live = a_device.LiveMemoryStats();
			static constexpr const char* kSites[] = { "root-constant pages", "preprocess pages", "descriptor heaps", "buffers", "textures", "heaps", "imports", "other" };
			static constexpr const char* kKinds[] = { "device-local", "ReBAR", "system memory" };
			static_assert(std::size(kSites) == static_cast<std::size_t>(LiveMemorySite::Count));
			static_assert(std::size(kKinds) == static_cast<std::size_t>(LiveMemoryKind::Count));
			for (std::size_t site = 0; site < std::size(kSites); ++site)
				for (std::size_t kind = 0; kind < std::size(kKinds); ++kind) {
					const auto bytes = live.bytes[site][kind];
					if (!bytes)
						continue;
					const bool deviceLocal = kind != static_cast<std::size_t>(LiveMemoryKind::System);
					if (deviceLocal)
						a_part.ledgerBytes += bytes;
					else
						a_part.ledgerSystemBytes += bytes;
					a_part.rows.push_back({ .name = fmt::format("BasicRHI {} ({})", kSites[site], kKinds[kind]),
						.owner = "ORG/Device memory",
						.type = "Device memory",
						.source = "ORG",
						.category = "ORG/Device memory",
						.detail = fmt::format("{} allocations", live.allocations[site][kind]),
						.bytes = bytes,
						.flags = kRowNotCounted | kRowInternal,
						.deviceLocal = deviceLocal });
				}
		}

		/** @brief The owner that a_name shows, else a_unattributed, unless the row has one. */
		void OwnByName(Row& a_row, const std::string& a_name, const char* a_unattributed)
		{
			if (a_row.owner.empty())
				a_row.owner = OwnerFromResourceName(a_name);
			if (a_row.owner.empty())
				a_row.owner = OwnerFromD3DName(a_name);
			if (a_row.owner.empty()) {
				a_row.owner = a_unattributed;
				a_row.flags |= kRowUnattributed;
			}
		}

		/** @brief The images made with memory of their own, which no tracked resource counts. */
		void AppendOwnImages(GraphPart& a_part)
		{
			auto images = OwnImages();
			std::ranges::move(RenderGraph::Engine::Native::OwnImages(), std::back_inserter(images));
			for (auto& image : images) {
				Row row;
				OwnByName(row, image.name, "Unattributed/Own images");
				row.name = image.name.empty() ? "(unnamed image)" : std::move(image.name);
				row.detail = std::move(image.detail);
				row.type = "Texture";
				row.source = "ORG";
				row.category = "ORG/Committed texture";
				row.bytes = image.bytes;
				a_part.rows.push_back(std::move(row));
			}
		}

		/** @brief The driver's device memory report. Its "device memory" includes what others allocate on the device, such as DLSS. */
		void ReadDriverReport(GraphPart& a_part, rhi::Device a_device)
		{
			const auto objects = a_device.DriverObjectStats();
			if (!objects.memoryReport || !vkGetPhysicalDeviceMemoryProperties)
				return;
			VkPhysicalDeviceMemoryProperties memory{};
			vkGetPhysicalDeviceMemoryProperties(rhi::vulkan::get_physical_device(a_device), &memory);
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

		void AppendTrackedResources(GraphPart& a_part, org::RenderGraph& a_graph)
		{
			std::vector<org::memory::ResourceMemoryRecord> records;
			a_graph.GetMemorySnapshotProvider().BuildSnapshot(records);
			a_part.rows.reserve(records.size());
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
				row.owner = record.owner.empty() && aliasPool ? "ORG/Alias pools" : record.owner;
				OwnByName(row, record.resourceName, "Unattributed/ORG");
				if (aliasPool)
					row.flags |= kRowInternal;
				if (!record.CountsTowardTotal())
					row.flags |= kRowAliased | kRowNotCounted;
				a_part.rows.push_back(std::move(row));
			}
		}

		/** @brief BasicRHI's two segment groups, video memory first. */
		std::vector<Heap> HeapsOf(const GraphMemory::Heaps& a_heaps)
		{
			const auto heap = [](std::uint32_t a_index, const GraphMemory::Segment& a_segment) {
				return Heap{ .index = a_index,
					.deviceLocal = a_index == kVideoHeap,
					.hasBudget = a_segment.valid,
					.size = a_segment.capacity ? a_segment.capacity : a_segment.budget,
					.usage = a_segment.usage,
					.budget = a_segment.budget,
					.usageAtBudget = a_segment.usageAtBudget };
			};
			return { heap(kVideoHeap, a_heaps.local), heap(kSystemHeap, a_heaps.system) };
		}

		/** @brief Whether ORG made the label for a memory group ("[Mapped]", "scope [PerFrame]"). */
		bool IsGroupLabel(std::string_view a_label)
		{
			for (std::size_t group = 0; group < org::memory::kMemoryGroups; ++group)
				if (a_label.ends_with(fmt::format("[{}]", org::MemoryGroupName(static_cast<org::MemoryGroup>(group)))))
					return true;
			return false;
		}

		/**
		 * @brief ORG's allocator by owner label. A label set by host code (texture streaming's windows) counts, as no tracked row has those bytes.
		 * ORG's memory group labels and its unlabelled memory are listed only.
		 */
		void AppendAllocatorOwners(GraphPart& a_part)
		{
			for (const auto& owner : GraphMemory::ReadOwners()) {
				const bool counted = !owner.label.empty() && !IsGroupLabel(owner.label);
				for (const bool video : { true, false }) {
					const auto bytes = video ? owner.videoBytes : owner.systemBytes;
					if (!bytes)
						continue;
					const auto path = GraphMemory::OwnerPath(owner.label);
					a_part.rows.push_back({ .name = fmt::format("{} ({} allocations{})", path, owner.count, video ? "" : ", system memory"),
						.owner = path,
						.type = "Allocation",
						.source = "ORG",
						.category = "ORG/Allocator",
						.detail = !video && owner.spilledBytes ? fmt::format("{:.1f} MB spilled from video memory", MiB(owner.spilledBytes)) : std::string(),
						.bytes = bytes,
						.flags = counted ? 0u : (kRowNotCounted | kRowInternal),
						.deviceLocal = video });
				}
			}
		}

		/** @brief The bytes of the counted rows in video or system memory that have all of a_flags. */
		std::uint64_t CountedBytes(const Snapshot& a_snapshot, bool a_deviceLocal, std::uint32_t a_flags = 0)
		{
			std::uint64_t bytes = 0;
			for (const auto& row : a_snapshot.rows)
				if (row.deviceLocal == a_deviceLocal && !(row.flags & kRowNotCounted) && (row.flags & a_flags) == a_flags)
					bytes += row.bytes;
			return bytes;
		}

		// From the driver's usage of the device-local heaps down to resources. Each total's children add up to it, with a residual for the rest.
		std::vector<Line> Reconcile(const Snapshot& a_snapshot, const GraphPart& a_graph)
		{
			const Heap& heap = a_snapshot.heaps[kVideoHeap];
			const auto graphCounted = CountedBytes(a_snapshot, true);
			const auto graphAliasPools = CountedBytes(a_snapshot, true, kRowInternal);
			// The ledger is exact, so what resources and slack leave of it is untracked.
			const auto untracked = Signed(a_graph.ledgerBytes) - Signed(graphCounted) - Signed(a_graph.slack);

			std::vector<Line> lines;
			lines.push_back({ "Device-local heap usage (driver)", heap.usage, Kind::Total, 0,
				heap.usageAtBudget ? "at the driver's budget: AMD reports no more than the budget, so the real usage may be higher" :
									 "the process's usage of the device-local heaps" });

			lines.push_back({ "ORG allocated", a_graph.ledgerBytes, Kind::Total, 1, "every device-local vkAllocateMemory BasicRHI made and has not freed (its live ledger)" });
			lines.push_back({ "ORG resources", graphCounted - graphAliasPools, Kind::Attributed, 2, {} });
			const auto relocation = org::relocation::GetStats();
			if (relocation.awaitingRetirement)
				lines.push_back({ "Relocations awaiting retirement", relocation.awaitingRetirementBytes, Kind::Residual, 3,
					fmt::format("{} old backings of moved resources the GPU may still read; part of the line above", relocation.awaitingRetirement) });
			if (relocation.poisonKept)
				lines.push_back({ "Poisoned ranges kept", relocation.poisonKeptBytes, Kind::Residual, 3,
					fmt::format("{} freed allocations held after their poison fill (org.relocation_poison); part of the line above", relocation.poisonKept) });
			lines.push_back({ "ORG alias pools", graphAliasPools, Kind::Attributed, 2, "memory placed resources alias; they are listed but not counted" });
			lines.push_back({ "Allocator slack", a_graph.slack, Kind::Residual, 2, "free space in the allocator's blocks" });
			lines.push_back({ "Allocations not tracked", Clamp(untracked), Kind::Residual, 2,
				untracked < 0 ? fmt::format("the rows above claim {:.1f} MB more than was allocated: some memory is counted twice", MiB(Clamp(-untracked))) :
								"device memory no resource claims (descriptor heaps, buffers made outside the graph); the list's ORG/Device memory rows give each site" });

			const std::int64_t opaque = Signed(heap.usage) - Signed(a_graph.ledgerBytes);
			lines.push_back({ "Not accounted by ORG", Clamp(opaque), Kind::Opaque, 1,
				opaque < 0 ? fmt::format("ORG accounts for {:.1f} MB more than the driver reports", MiB(Clamp(-opaque))) :
							 "swapchain, pipelines, descriptor and query pools, the driver's own, other APIs in the process" });
			for (const auto& [what, bytes] : a_graph.driver)
				lines.push_back({ "Driver: " + what, bytes, Kind::Opaque, 2, "from the driver's device memory report; part of the line above" });
			if (a_graph.driverDeviceMemory) {
				std::int64_t rest = opaque;
				for (const auto& [what, bytes] : a_graph.driver)
					rest -= Signed(bytes);
				const std::int64_t others = Signed(a_graph.driverDeviceMemory) - Signed(a_graph.ledgerBytes);
				lines.push_back({ "Device memory of others", Clamp(others), Kind::Opaque, 2,
					"allocations on the device that BasicRHI did not make: the upscaler, frame generation, the swapchain; part of the line above" });
				lines.push_back({ "Outside the device", Clamp(rest - others), Kind::Opaque, 2,
					"the kernel counts it for the process and the device reports nothing: other devices in the process, the driver's own; part of the line above" });
			}
			return lines;
		}

		// The same for system memory the GPU reads.
		std::vector<Line> ReconcileNonLocal(const Snapshot& a_snapshot, const GraphPart& a_graph)
		{
			const auto& heap = a_snapshot.heaps[kSystemHeap];
			const auto graphRows = CountedBytes(a_snapshot, false);
			std::vector<Line> lines;
			lines.push_back({ "System-memory heap usage (driver)", heap.usage, Kind::Total, 0,
				heap.hasBudget && heap.usage >= heap.budget ? "at or past the driver's budget for system memory the GPU maps" :
															  "the process's usage of the heaps that are not device-local" });
			lines.push_back({ "ORG allocated", a_graph.ledgerSystemBytes, Kind::Total, 1, "every system-memory vkAllocateMemory BasicRHI made and has not freed" });
			lines.push_back({ "ORG resources", graphRows, Kind::Attributed, 2, {} });
			lines.push_back({ "Allocations not tracked", Clamp(Signed(a_graph.ledgerSystemBytes) - Signed(graphRows)), Kind::Residual, 2, {} });
			const std::int64_t opaque = Signed(heap.usage) - Signed(a_graph.ledgerSystemBytes);
			lines.push_back({ "Not accounted by ORG", Clamp(opaque), Kind::Opaque, 1,
				opaque < 0 ? fmt::format("ORG accounts for {:.1f} MB more than the driver reports", MiB(Clamp(-opaque))) :
							 "the driver's own, other APIs in the process, memory spilled out of video memory" });
			return lines;
		}

	}

	Snapshot Current()
	{
		Snapshot snapshot;
		const auto heaps = GraphMemory::ReadHeaps();
		auto* host = RenderGraphRuntime::Get().Host();
		auto* graph = host ? org::host::Graph(*host) : nullptr;
		if (!heaps.local.valid || !graph)
			return snapshot;
		snapshot.heaps = HeapsOf(heaps);

		GraphPart part;
		part.slack = Clamp(Signed(heaps.local.allocatorBlocks) - Signed(heaps.local.allocatorUsed));
		const auto device = org::host::Device(*host);
		AppendTrackedResources(part, *graph);
		ReadGraphLedger(part, device);
		AppendOwnImages(part);
		ReadDriverReport(part, device);
		AppendAllocatorOwners(part);

		snapshot.rows = std::move(part.rows);
		for (auto& row : snapshot.rows)
			row.heapIndex = row.deviceLocal ? kVideoHeap : kSystemHeap;
		snapshot.heaps[kVideoHeap].attributed = CountedBytes(snapshot, true);
		snapshot.heaps[kSystemHeap].attributed = CountedBytes(snapshot, false);

		snapshot.reconciliation = Reconcile(snapshot, part);
		snapshot.nonLocalReconciliation = ReconcileNonLocal(snapshot, part);
		return snapshot;
	}

	namespace
	{
		nlohmann::json RelocationJson()
		{
			using namespace org::relocation;
			const auto stats = GetStats();
			nlohmann::json json = { { "moved", stats.moved }, { "movedBytes", stats.movedBytes }, { "retired", stats.retired },
				{ "retiredBytes", stats.retiredBytes }, { "awaitingRetirement", stats.awaitingRetirement },
				{ "awaitingRetirementBytes", stats.awaitingRetirementBytes }, { "journalHead", stats.journalHead }, { "stress", Service::Get().Stress() } };
			json["ignored"] = nlohmann::json::object();
			for (std::size_t i = 0; i < stats.ignored.size(); ++i)
				json["ignored"][IgnoreReasonName(static_cast<IgnoreReason>(i))] = stats.ignored[i];
			json["records"] = nlohmann::json::object();
			for (std::size_t i = 0; i < stats.records.size(); ++i)
				json["records"][ClassName(static_cast<Class>(i))] = { { "count", stats.records[i] }, { "bytes", stats.recordBytes[i] } };
			json["poison"] = { { "kept", stats.poisonKept }, { "keptBytes", stats.poisonKeptBytes } };
			// Only StaticTextures' blocks hold relocation sources and targets.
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
		 * @brief Every engine texture, oldest first, with its holder counts. More than one ORG row for a uid means a retired backing still waits for
		 * the GPU. Textures outside the usual bucket of the histogram are held by something more, such as a feature's binding.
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

	std::string JsonText()
	{
		const auto snapshot = Current();
		nlohmann::json json;
		for (const auto& heap : snapshot.heaps)
			json["heaps"].push_back({ { "index", heap.index }, { "deviceLocal", heap.deviceLocal }, { "size", heap.size }, { "usage", heap.usage },
				{ "budget", heap.budget },
				{ "attributed", heap.attributed }, { "usageAtBudget", heap.usageAtBudget } });
		const auto addLines = [&](const char* a_key, const std::vector<Line>& a_lines) {
			for (const auto& line : a_lines)
				json[a_key].push_back({ { "label", line.label }, { "bytes", line.bytes }, { "depth", line.depth }, { "kind", static_cast<int>(line.kind) },
					{ "note", line.note } });
		};
		addLines("reconciliation", snapshot.reconciliation);
		addLines("nonLocalReconciliation", snapshot.nonLocalReconciliation);
		// The kernel's figures do not depend on the API.
		if (const auto gpu = basic_telemetry::process_memory::ReadGpu(); gpu.valid)
			json["kernel"] = { { "localUsage", gpu.localUsage }, { "localBudget", gpu.localBudget }, { "nonLocalUsage", gpu.nonLocalUsage },
				{ "nonLocalBudget", gpu.nonLocalBudget } };
		// Private bytes include driver commit that is not in RAM.
		if (const auto process = basic_telemetry::process_memory::ReadProcess(); process.valid)
			json["process"] = { { "privateBytes", process.privateBytes }, { "workingSet", process.workingSet }, { "peakWorkingSet", process.peakWorkingSet } };
		json["relocation"] = RelocationJson();
		json["engineTextures"] = EngineTexturesJson(snapshot);
		json["heldVersions"] = HeldVersionsJson();
		for (const auto& row : snapshot.rows)
			json["rows"].push_back({ { "name", row.name }, { "owner", row.owner }, { "type", row.type }, { "source", row.source },
				{ "detail", row.detail }, { "bytes", row.bytes }, { "uid", row.uid }, { "flags", row.flags }, { "deviceLocal", row.deviceLocal },
				{ "heap", row.heapIndex } });
		return json.dump(1, '\t', false, nlohmann::json::error_handler_t::replace);
	}

	std::filesystem::path WriteJson(const std::filesystem::path& a_directory)
	{
		const auto text = JsonText();
		const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		auto path = a_directory / fmt::format("CommunityShaders-VRAM-{}.json", stamp);
		std::ofstream file(path, std::ios::binary);
		if (!file)
			return {};
		file << text;
		return file ? path : std::filesystem::path();
	}
}
