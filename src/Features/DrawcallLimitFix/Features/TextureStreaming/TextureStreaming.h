#pragma once

// Joins the core in src/TextureStreaming, which knows nothing of DCLF, to DCLF: window builds as graph work, the swaps into material bindings,
// and the demand. All but the feedback pass run on the streaming worker's low-priority thread.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <cstdint>

namespace TextureStreaming
{
	class DemandSink;
}

namespace DCLF::Features::Streaming
{
	Api::Feature Feature();

	/** @brief The finest footprint of each material's objects, measured by the shaders, else estimated. The streaming worker's thread. */
	void Demand(::TextureStreaming::DemandSink& a_sink);

	/** @brief What the last tick made of the shaders' reports, and the past users' words met since the last take. */
	struct ReportStats
	{
		std::uint32_t materials = 0, materialsReporting = 0, grassSlots = 0, grassReporting = 0;
		std::uint64_t pastWords = 0;  // in the slot as it passed on, of the copy's epochs: refused only for their tenancy
	};
	/** @brief Any thread. */
	ReportStats TakeReportStats();

	/** @brief A test's: logs how many material views draw their shell's current window, and samples of those that do not. */
	void ReportBindings();
}
