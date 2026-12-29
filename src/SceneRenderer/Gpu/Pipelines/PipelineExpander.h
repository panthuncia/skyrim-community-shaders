#pragma once

// Adds likely neighbours of the keys the manifests list, so a key no session met is still built at startup. A rule derives keys only from
// listed keys, never from another rule's, and takes every input from them. Expanded keys are marked (PipelineKeySet::AddExpanded): a
// failed build isn't offered again, and a built one joins the local manifest only when play asks for it.

#include "SceneRenderer/Gpu/Pipelines/PipelineKeySource.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SceneRenderer
{
	/** @brief Run it after the manifest sources. */
	class PipelineCombinationExpander final : public PipelineKeySource
	{
	public:
		/** @brief The engine state bits a main line's build reads, or none when malformed. */
		using StateBitsOf = std::function<std::optional<std::uint32_t>(const PipelineWords& a_identity)>;

		explicit PipelineCombinationExpander(StateBitsOf a_stateBitsOf) : stateBitsOf(std::move(a_stateBitsOf)) {}

		std::string_view Name() const override { return "expanded"; }
		void Collect(PipelineKeySet& a_set) override;

		/** @brief Each rule's name and the keys it added. */
		const std::vector<std::pair<std::string, std::size_t>>& RuleCounts() const { return ruleCounts; }

	private:
		StateBitsOf stateBitsOf;
		std::vector<std::pair<std::string, std::size_t>> ruleCounts;
		std::size_t skippedUnbuildable = 0;
	};
}
