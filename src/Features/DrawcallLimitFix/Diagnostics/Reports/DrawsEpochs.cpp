#include "Engine.h"
#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Extensions/Reports.h"
#include "SceneRenderer/Render/Internal.h"

#include <fmt/ranges.h>

namespace SceneRenderer
{
	std::string IndirectDraws::ForwardReport()
	{
		const auto f = std::exchange(impl->forward, { .submittedFrame = impl->forward.submittedFrame });
		return fmt::format(
				   "[DCLF] forward epoch: reached {} frames, {} epochs; not submitted: {} without this frame's colour epoch, "
				   "{} without a forward recording{}, {} with nothing to draw (no forward or refraction slot), {} failed{}\n",
				   f.reached, f.epochs, f.noColour, f.noRecording,
				   f.noRecording ? " <- NO FORWARD RECORDING" : "", f.empty, f.failed,
				   f.failed ? " <- EPOCH FAILED" : "") +
		       fmt::format(
				   "[DCLF] refraction: {} forward epochs drew the refraction normals, {} with refraction slots did not "
				   "(no refracting object, no refraction pipeline yet, or no refraction normals){}\n",
				   f.refraction, f.noRefraction,
				   f.noRefraction && !f.refraction ? " <- NO REFRACTION DRAW" : "");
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
		return fmt::format("[DCLF] shadow capability: phases {:#x}, {} rasterizer states", ShadowCapability(), DrawPipelines::Get().ShadowRasterStateCount());
	}
}
