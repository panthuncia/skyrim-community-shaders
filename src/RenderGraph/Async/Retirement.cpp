// Retirement: CS's retirement clock, OMS's join of the graph host's retired callback and a CPU pipeline's frame timeline.
#include "RenderGraph/Async/Retirement.h"

#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <ORGModuleServices/BackingPool.h>
#include <ORGModuleServices/GraphHostRetirement.h>

#include <atomic>
#include <utility>

namespace RenderGraph::Frame::Retirement
{
	namespace
	{
		org::services::GraphHostRetirement& State()
		{
			static org::services::GraphHostRetirement retirement([]() -> const org::GraphHost* { return RenderGraphRuntime::Get().Host(); });
			return retirement;
		}

		std::atomic<void (*)()> g_retiredWake{ nullptr };
	}

	const std::shared_ptr<org::services::RetirementClock>& Clock()
	{
		return State().Join().Clock();
	}

	std::uint64_t SubmittedPoint()
	{
		return State().Join().SubmittedPoint();
	}

	void NoteGraphSubmissionsRetired(std::uint64_t a_submissions)
	{
		State().Join().NoteGraphSubmissionsRetired(a_submissions);
		if (const auto wake = g_retiredWake.load(std::memory_order_acquire))
			wake();
	}

	void SetRetiredWake(void (*a_wake)())
	{
		if (void (*known)() = nullptr; !g_retiredWake.compare_exchange_strong(known, a_wake, std::memory_order_acq_rel) && known != a_wake)
			RenderGraph::Fatal("retirement", "a second listener asked for the graph's retired callback (SetRetiredWake), which has room for one");
	}

	void SetCpuFrameTimeline(std::shared_ptr<rhi::TimelinePtr> a_timeline)
	{
		State().SetCpuFrameTimeline(std::move(a_timeline));
	}

	void NoteCpuFrameOpened(std::uint64_t a_value)
	{
		State().Join().NoteCpuFrameOpened(a_value);
	}

	void NoteCpuFrameSignalled(std::uint64_t a_value)
	{
		State().Join().NoteCpuFrameSignalled(a_value);
	}

	void Poll()
	{
		State().Join().Poll();
	}
}
