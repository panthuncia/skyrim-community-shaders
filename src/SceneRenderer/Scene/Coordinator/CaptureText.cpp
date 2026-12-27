// The diagnostic capture's scene-lane sections, run at a pass's end only when a capture asks.

#include "Internal.h"

#include "SceneRenderer/Extensions/Registry.h"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace SceneRenderer::Scene
{
	std::string Coordinator::LeftOutText() const
	{
		const auto name = [](Ineligible a_reason) { return kIneligibleNames[static_cast<std::size_t>(a_reason)]; };
		std::string text = "shape\tname\tnever classified\tnot a candidate\tnot drawn in its last pass\n";
		for (const auto& [geometry, entry] : tracked) {
			if (entry.slot != kNoObjectSlot && entry.candidateReason == Ineligible::None && entry.accumulateReason == Ineligible::None)
				continue;
			std::string shape = geometry->name.c_str() ? geometry->name.c_str() : "";
			std::ranges::replace(shape, '\t', ' ');
			text += fmt::format("{:#x}\t{}\t{}\t{}\t{}\n", reinterpret_cast<std::uintptr_t>(geometry), shape, entry.candidateFrame ? 0 : 1, name(entry.candidateReason),
				name(entry.accumulateReason));
		}
		return text;
	}

	std::vector<std::string> Coordinator::SceneGrowthLines()
	{
		std::vector<std::string> lines;
		lines.push_back(fmt::format("tracked {}", tracked.size()));
		lines.push_back(fmt::format("walk order capacity {}", order.capacity()));
		lines.push_back(fmt::format("geometry index {}", geometryIndex.size()));
		lines.push_back(fmt::format("pipeline index {}", pipelineIndex.size()));
		lines.push_back(fmt::format("material index {}", materialIndex.size()));
		lines.push_back(fmt::format("material dependents {}", materialDependents.size()));
		lines.push_back(fmt::format("material owners {}", materialOwners.size()));
		lines.push_back(fmt::format("mirror unused records {}", mirror.UnusedRecords()));
		for (const auto& reportLines : Extensions::RegisteredReportLines()) {
			if (reportLines.point != Api::ReportPoint::CaptureGrowth)
				continue;
			std::string text;
			if (reportLines.text)
				reportLines.text(text);
			else if (reportLines.componentText)
				reportLines.componentText({ tables, ComponentState(reportLines.component.index), *this, reportLines.component.index }, text);
			std::istringstream stream(text);
			for (std::string line; std::getline(stream, line);)
				if (!line.empty())
					lines.push_back(std::move(line));
		}
		return lines;
	}
}
