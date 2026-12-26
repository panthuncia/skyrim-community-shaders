// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/ScheduleWindow.h"

#include "I18n/I18n.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <DebugUI/ScheduleInspector.h>
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <Render/RenderGraph/RenderGraph.h>

#include <atomic>

namespace RenderGraphSchedule
{
	namespace
	{
		std::atomic<bool> g_windowWants{ false };
		std::atomic<bool> g_devBenchWants{ false };
		// The newest traced schedule, for readers on any thread.
		std::atomic<std::shared_ptr<const org::PersistentScheduleSnapshot>> g_snapshot;
		bool g_windowOpen = false;                         // UI thread
		org::debugui::ScheduleInspectorState g_inspector;  // UI thread

		bool Wanted()
		{
			return g_windowWants.load(std::memory_order_acquire) || g_devBenchWants.load(std::memory_order_acquire);
		}
	}

	void Service()
	{
		auto* host = RenderGraphRuntime::Get().Host();
		const bool wanted = Wanted();
		if (!host || (!wanted && !host->ScheduleTraceEnabled()))
			return;
		if (host->ScheduleTraceEnabled() != wanted)
			host->SetScheduleTraceEnabled(wanted);
		// The inspector shows the first epoch's graph.
		const auto* graph = host->Graph();
		g_snapshot.store(graph ? graph->GetPersistentScheduleSnapshot() : nullptr, std::memory_order_release);
	}

	void SetTracing(Requester a_requester, bool a_enabled)
	{
		(a_requester == Requester::Window ? g_windowWants : g_devBenchWants).store(a_enabled, std::memory_order_release);
	}

	bool TracingEnabled()
	{
		return Wanted();
	}

	std::shared_ptr<const org::PersistentScheduleSnapshot> Snapshot()
	{
		return g_snapshot.load(std::memory_order_acquire);
	}

	void OpenWindow()
	{
		g_windowOpen = true;
		SetTracing(Requester::Window, true);
	}

	void DrawWindow()
	{
		if (!g_windowOpen)
			return;
		ImGui::SetNextWindowSize(ImVec2(1200.0f, 650.0f), ImGuiCond_FirstUseEver);
		bool open = true;
		// The ### suffix keeps the window's ID the same in every language.
		const auto title = std::format("{}###RenderGraphSchedule", T("ui.render_graph_schedule.title", "Render graph schedule"));
		if (ImGui::Begin(title.c_str(), &open)) {
			if (const auto snapshot = Snapshot())
				org::debugui::ShowScheduleInspector(*snapshot, g_inspector);
			else if (!RenderGraphRuntime::Get().Host())
				ImGui::TextWrapped("%s", T("ui.render_graph_schedule.not_started", "The render graph has not started yet."));
			else
				ImGui::TextWrapped("%s", T("ui.render_graph_schedule.no_schedule", "No schedule yet: the graph traces its executables from the next frame it compiles or runs."));
		}
		ImGui::End();
		if (!open) {
			g_windowOpen = false;
			SetTracing(Requester::Window, false);
		}
	}
}
