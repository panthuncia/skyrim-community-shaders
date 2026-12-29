// CS_DCLF_STATS.

#include "Features/DrawcallLimitFix/Features/TextureTransforms/TextureTransformsPool.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/Observation.h"

namespace DCLF::Features::TextureTransforms
{
	namespace
	{
		// The producers run one at a time in frame order.
		std::uint64_t lineFrames = 0, lineEntries = 0, lineChanged = 0, lineUnread = 0;
	}

	void CountPoolLine(std::size_t a_count, std::uint64_t a_changed, std::uint64_t a_unread)
	{
		++lineFrames;
		lineEntries += a_count;
		lineChanged += a_changed;
		lineUnread += a_unread;
		if (lineFrames < 300)
			return;
		if (Diagnostics::Observe().stats) {
			const double n = static_cast<double>(lineFrames);
			logger::info(
				"[DCLF] frame values' texture transforms: {} frames; a frame {:.0f} material rows sampled, {:.1f} changed (scrolled) and sent; {} unread "
				"(no frame start read them yet)",
				lineFrames, lineEntries / n, lineChanged / n, lineUnread);
		}
		lineFrames = lineEntries = lineChanged = lineUnread = 0;
	}
}
