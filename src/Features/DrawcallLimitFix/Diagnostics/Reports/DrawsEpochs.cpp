#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Render/Internal.h"

#include <fmt/ranges.h>

namespace SceneRenderer
{
	ForwardStats IndirectDraws::TakeForwardStats()
	{
		return std::exchange(impl->forward, { .submittedFrame = impl->forward.submittedFrame });
	}

	std::string IndirectDraws::VisibilityReport()
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return {};
		auto& r = *impl->scene->visibilityReadback;
		const auto take = [](std::atomic<std::uint64_t>& a_counter) { return a_counter.exchange(0, std::memory_order_relaxed); };
		std::string text = fmt::format(
			"[DCLF] accumulated writes: {} batches decoded, {} late events dropped; {} write lists made at Main::Update's entry ({} full), {} set, {} cleared; "
			"{:.1f} us on the main thread\n",
			take(r.batches), take(r.stale), take(r.writeLists), take(r.fullWrites), take(r.writesSet), take(r.writesCleared),
			double(take(r.writeNs)) / 1000.0);
		Extensions::ReportTextAt(Api::ReportPoint::AccumulatedWrites, text);
		return text;
	}

	std::string IndirectDraws::ShadowCapabilityReport() const
	{
		const auto& c = impl->shadowEngine->capabilityStats;
		return fmt::format("[DCLF] shadow capability: phases {:#x}, {} rasterizer states in the catalog; {} changes since startup, {} of them views it did not foresee{}{}",
			ShadowCapability(), DrawPipelines::Get().ShadowRasterStateCount(), c.changes, c.defects, c.defects ? " <- PHASES" : " <- OK",
			c.lastCause.empty() ? "" : " (last: " + c.lastCause + ")");
	}
}
