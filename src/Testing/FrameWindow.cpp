// The test command "frame-window". See FrameWindow.h.
#include "Testing/FrameWindow.h"

#if !defined(CS_RELEASE_PROFILE)

#	include <algorithm>
#	include <chrono>
#	include <vector>

namespace Testing::FrameWindow
{
	namespace
	{
		std::string label = "-";
		std::vector<float> frameMs;
		std::chrono::steady_clock::time_point lastPresent{};
	}

	void Start(const std::string& a_label)
	{
		if (label != "-" && !frameMs.empty()) {
			std::ranges::sort(frameMs);
			double total = 0.0;
			for (const float ms : frameMs)
				total += ms;
			logger::info("[TEST] frame window '{}': {} frames, mean {:.2f} ms, p50 {:.2f}, p95 {:.2f}, max {:.2f}", label, frameMs.size(), total / static_cast<double>(frameMs.size()),
				frameMs[frameMs.size() / 2], frameMs[frameMs.size() * 95 / 100], frameMs.back());
		}
		label = a_label;
		frameMs.clear();
	}

	void OnPresent()
	{
		const auto now = std::chrono::steady_clock::now();
		if (label != "-" && lastPresent.time_since_epoch().count())
			frameMs.push_back(std::chrono::duration<float, std::milli>(now - lastPresent).count());
		lastPresent = now;
	}
}

#endif
