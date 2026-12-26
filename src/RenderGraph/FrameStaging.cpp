// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/FrameStaging.h"

#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Fatal.h"

#include <OpenRenderGraph/Runtime.h>

#include <algorithm>
#include <exception>
#include <format>
#include <string>

namespace RenderGraph
{
	Staging AcquireStaging(std::string_view a_area, std::uint64_t a_bytes, org::FrameArena::OversizeMemory a_memory)
	{
		auto* runtime = org::Runtime::Current();
		if (!runtime || !runtime->Arena())
			Fatal(a_area, "a staging region was asked for with no render graph runtime");
		try {
			return runtime->Arena()->AcquireOversize((std::max)(a_bytes, std::uint64_t{ 4 }), a_memory);
		} catch (const std::exception& e) {
			Fatal(a_area, std::format("a staging region of {} bytes could not be made: {}", a_bytes, e.what()));
		}
	}

	bool PrewarmStaging(std::string_view a_area, std::uint64_t a_bytes, std::uint32_t a_count, org::FrameArena::OversizeMemory a_memory)
	{
		auto* runtime = org::Runtime::Current();
		if (!runtime || !runtime->Arena())
			return false;
		return Frame::Detach(Frame::Executor::Background, "staging chunks made ahead",
			[arena = runtime->Arena(), area = std::string(a_area), a_bytes, a_count, a_memory] {
				ZoneScopedN("CS.Staging.Prewarm");
				const auto made = arena->PrewarmEmpty(a_bytes, a_count, a_memory);
				ZoneValue(made);
				if (made)
					logger::info("[ORG] staging: {} chunk(s) of {:.1f} MB made ahead for {}", made, static_cast<double>(a_bytes) / (1024.0 * 1024.0), area);
			});
	}
}
