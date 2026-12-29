#pragma once

#include <Render/RenderGraph/ScheduleTrace.h>

#include <cstdint>
#include <memory>

/** @brief The menu's "Render graph schedule" window and the DevBench tool communityshaders.schedule (docs/development/render-graph-schedule.md). */
namespace RenderGraphSchedule
{
	enum class Requester : std::uint8_t
	{
		Window,
		DevBench,
	};

	/** @brief The graph traces while any requester wants it, from the next frame's end. Any thread. */
	void SetTracing(Requester a_requester, bool a_enabled);
	/** @brief Any thread. */
	bool TracingEnabled();

	/** @brief Null before a traced frame. Any thread. */
	std::shared_ptr<const org::PersistentScheduleSnapshot> Snapshot();

	/** @brief At each frame's end. Host thread. */
	void Service();

	/** @brief UI thread. */
	void OpenWindow();
	/** @brief UI thread, inside an ImGui frame. */
	void DrawWindow();
}
