#pragma once

// A slot nobody registers draws nothing, and a key outside a DeferredRanges family is in no range.

#include "SceneRenderer/Api/DeferredRanges.h"
#include "SceneRenderer/Scene/Model/Records.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace SceneRenderer::Extensions
{
	inline constexpr std::size_t kDeferredRanges = Api::kDeferredRanges;

	struct DeferredRangeEntry
	{
		bool taken = false;
		Api::DeferredRangeContribution contribution;
		std::string name;
		std::string colourRange;  // "cs.dclf.deferred.<name>"
	};
	using DeferredRangeSet = std::array<DeferredRangeEntry, kDeferredRanges>;

	// After the program families. Fatal if a range's family is not a DeferredRanges build.
	void ResolveDeferredRanges(const std::array<Api::DeferredRangeContribution, kDeferredRanges>& a_registered);
	const DeferredRangeSet& DeferredRanges();

	struct DeferredDraws
	{
		std::uint32_t ranges = 0;
		std::array<std::uint8_t, kDeferredRanges> stencilRef{};
	};
	DeferredDraws DeferredDrawsOf(const PipelineKey& a_key);
}
