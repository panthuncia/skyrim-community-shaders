#include "SceneRenderer/Render/Internal.h"

namespace SceneRenderer
{
	std::string IndirectDraws::Impl::RevisionReport()
	{
		// The frames after the first of each window, which logged itself.
		auto& rv = revisions;
		std::string text;
		for (std::uint32_t e = 0, count = EpochCount(); e < count; ++e) {
			if (const auto unrevised = std::exchange(rv.unrevised[e], 0))
				text += fmt::format("[DCLF] {} epoch: {} frames without the revision's shape <- UNREVISED\n", EpochTraitsOf(e).name, unrevised);
			if (const auto clamped = std::exchange(rv.latchClamped[e], 0))
				text += fmt::format("[DCLF] {} epoch: {} frames with values past its latch <- LATCH\n", EpochTraitsOf(e).name, clamped);
		}
		const auto main = std::exchange(unbuilt, {});
		if (const auto shadow = std::exchange(shadowUnbuilt, 0); main[kAsyncZPrepass] || main[kAsyncColour] || shadow)
			text += fmt::format("[DCLF] covered epochs without the installed publication's payload: Z-prepass {}, colour {}, shadow {} <- UNBUILT\n", main[kAsyncZPrepass],
				main[kAsyncColour], shadow);
		return text;
	}
}
