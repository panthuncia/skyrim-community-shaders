
#include "RenderGraph/MemoryWindow.h"

#include "Vram/VramLedger.h"

#include <DebugUI/MemoryIntrospectionWidget.h>
#include <implot.h>

#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace RenderGraphMemory
{
	namespace
	{
		bool g_windowOpen = false;                    // UI thread
		org::ui::MemoryIntrospectionWidget g_widget;  // UI thread
		const auto g_start = std::chrono::steady_clock::now();

		org::ui::MemorySnapshot Snapshot(const Vram::Snapshot& a_snapshot)
		{
			constexpr auto same = [](std::uint32_t a, std::uint32_t b) { return a == b; };
			static_assert(same(Vram::kRowAliased, org::ui::MemoryRowFlag_Aliased) && same(Vram::kRowNotCounted, org::ui::MemoryRowFlag_NotCounted) &&
						  same(Vram::kRowUnattributed, org::ui::MemoryRowFlag_Unattributed) &&
						  same(Vram::kRowInternal, org::ui::MemoryRowFlag_Internal));

			org::ui::MemorySnapshot out;
			std::unordered_map<std::string, std::uint64_t> categories;
			out.resources.reserve(a_snapshot.rows.size());
			for (const auto& row : a_snapshot.rows) {
				if (!(row.flags & Vram::kRowNotCounted)) {
					out.totalBytes += row.bytes;
					categories[row.category + (row.deviceLocal ? "" : " (host)")] += row.bytes;
				}
				out.resources.push_back({ .name = row.name,
					.type = row.detail.empty() ? row.type : row.type + " " + row.detail,
					.bytes = row.bytes,
					.uid = row.uid,
					.owner = row.owner,
					.source = row.source,
					.heap = row.deviceLocal ? "Device" : "Host",
					.flags = row.flags });
			}
			for (auto& [label, bytes] : categories)
				if (bytes)
					out.categories.push_back({ label, bytes });
			std::ranges::sort(out.categories, [](const auto& a, const auto& b) { return a.bytes > b.bytes; });

			for (const auto& heap : a_snapshot.heaps)
				out.heaps.push_back({ .label = fmt::format("Heap {} ({:.1f} GiB)", heap.index, double(heap.size) / (1024.0 * 1024.0 * 1024.0)),
					.usageBytes = heap.usage,
					.budgetBytes = heap.budget,
					.attributedBytes = heap.attributed,
					.deviceLocal = heap.deviceLocal });
			for (const auto& line : a_snapshot.reconciliation)
				out.reconciliation.push_back({ .label = line.label,
					.bytes = line.bytes,
					.kind = static_cast<org::ui::MemoryReconciliationKind>(line.kind),
					.depth = line.depth,
					.note = line.note });
			return out;
		}

		// The rows are thousands of strings.
		org::ui::MemorySnapshot g_snapshot;  // UI thread
		std::chrono::steady_clock::time_point g_snapshotTime{};

	}

	void OpenWindow()
	{
		g_windowOpen = true;
	}

	void DrawWindow()
	{
		if (!g_windowOpen)
			return;
		if (!ImPlot::GetCurrentContext())
			ImPlot::CreateContext();
		const auto now = std::chrono::steady_clock::now();
		if (std::chrono::duration<double>(now - g_snapshotTime).count() >= 0.5) {
			g_snapshot = Snapshot(Vram::Current());
			g_snapshotTime = now;
		}
		g_widget.PushFrameSample(std::chrono::duration<double>(now - g_start).count(), g_snapshot.totalBytes);
		ImGui::SetNextWindowSize(ImVec2(1100.0f, 650.0f), ImGuiCond_FirstUseEver);
		// The persistent graph's batches are not readable while it runs.
		g_widget.Draw(&g_windowOpen, &g_snapshot, nullptr);
	}
}
