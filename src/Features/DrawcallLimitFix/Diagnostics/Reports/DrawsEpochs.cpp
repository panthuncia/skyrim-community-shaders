#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Render/Internal.h"

#include <fmt/ranges.h>

namespace SceneRenderer
{
	std::string IndirectDraws::SharedEpochReport()
	{
		if (!impl)
			return {};
		// Report while an epoch shares a main shape, as the forward epoch does.
		bool due = false;
		for (std::uint32_t e = 0; e < EpochCount() && !due; ++e) {
			const auto& traits = EpochTraitsOf(e);
			due = traits.sharesWith != kNoEpoch && EpochTraitsOf(traits.sharesWith).shape == ShapeKind::Main;
		}
		if (!due)
			return {};
		std::string text;
		Extensions::ReportTextAt(Api::ReportPoint::AsyncWorkForward, text);
		return text;
	}

	SharedEpochStats IndirectDraws::TakeSharedEpochStats(std::uint32_t a_epoch)
	{
		if (!impl || a_epoch >= EpochCount())
			return {};
		auto& f = impl->sharedEpochs[a_epoch];
		const SharedEpochStats taken = f;
		f = {};
		f.submittedFrame = taken.submittedFrame;
		return taken;
	}

	std::string IndirectDraws::VisibilityReport()
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return {};
		auto& r = *impl->scene->visibilityReadback;
		const auto take = [](std::atomic<std::uint64_t>& a_counter) { return a_counter.exchange(0, std::memory_order_relaxed); };
		std::string text = fmt::format(
			"[DCLF] accumulated writes: {} batches decoded, {} late events dropped; {} write lists made at Main::Update's entry ({} full), {} set, {} cleared, "
			"{} of a released publication; {:.1f} us on the main thread\n",
			take(r.batches), take(r.stale), take(r.writeLists), take(r.fullWrites), take(r.writesSet), take(r.writesCleared), take(r.writesExpired),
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
