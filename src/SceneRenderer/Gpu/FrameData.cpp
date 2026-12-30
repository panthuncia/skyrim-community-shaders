#include "SceneRenderer/Gpu/FrameData.h"

#include "SceneRenderer/Observe/Observation.h"

namespace SceneRenderer
{
	namespace
	{
		// Render thread only.
		std::map<std::string, FrameData::Counts, std::less<>> counts;
		std::uint64_t frames = 0;
		std::atomic<std::uint32_t> renderThread{ 0 };
	}

	bool FrameData::Enabled()
	{
		return DCLF::Diagnostics::Observe().stats;
	}

	void FrameData::EndFrame()
	{
		renderThread.store(::GetCurrentThreadId(), std::memory_order_relaxed);
		++frames;
	}

	void FrameData::Note(std::string_view a_where, std::size_t a_bytes)
	{
		if (!a_bytes || !Enabled() || ::GetCurrentThreadId() != renderThread.load(std::memory_order_relaxed))
			return;
		auto it = counts.find(a_where);
		if (it == counts.end())
			it = counts.emplace(std::string(a_where), Counts{}).first;
		it->second.bytes += a_bytes;
		++it->second.writes;
	}

	FrameData::Taken FrameData::Take()
	{
		if (!frames || counts.empty())
			return {};
		Taken taken{ frames, std::move(counts) };
		counts.clear();
		frames = 0;
		return taken;
	}
}
