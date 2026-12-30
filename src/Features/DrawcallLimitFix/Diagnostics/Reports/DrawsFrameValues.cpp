#include "Draws.h"

#include "Features/DrawcallLimitFix/Diagnostics/Draws/DrawsState.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Gpu/FrameData.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/LatePoses/LatePoseOverrides.h"

namespace DCLF::Reports
{
	std::string FrameValuesLine()
	{
		const auto c = FrameValues::Get().TakeCounters();
		if (!c.frames)
			return {};
		const double n = static_cast<double>(c.frames);
		auto line = fmt::format("[DCLF] frame values: {} frames; {:.1f} runs ({:.1f} KB) sent a frame", c.frames, c.runs / n, c.bytes / n / 1024.0);
		// What Kick reserved for each upload.
		line += fmt::format("; staging: {:.1f} MB reserved a frame, overflow {:.1f} MB ({} uploads wrote there, {} reserved the bound themselves)", c.stagingReserved / n / (1024.0 * 1024.0),
			c.overflowBytes / (1024.0 * 1024.0), c.overflowUploads, c.fullReservations);
		if (c.wholeResends)
			line += fmt::format(", {} uploads sent whole (their runs outgrew the table)", c.wholeResends);
		if (c.unplannedSkins)
			line += fmt::format("; {:.1f} skin palettes a frame taken while the plan held an older skin", c.unplannedSkins / n);
		if (c.waitingSkins)
			line += fmt::format("; {} skin palettes waited for the plan of a replaced skin with another bone count", c.waitingSkins);
		if (c.aheadUploads)
			line += fmt::format("; {} uploads sent a later ticket's rows", c.aheadUploads);
		// Rows waiting for a bigger version of their buffer, and shading field values waiting for a pool row.
		if (c.rowsPastVersion || c.fieldsHeld)
			line += fmt::format("; held back past the versions: {} rows, {} field values (summed over uploads)", c.rowsPastVersion, c.fieldsHeld);
		if (const auto late = LatePoses::TakeReport(); !late.empty())
			line += "; " + late;
		if (auto& s = Diagnostics::DrawsState::Get().frameValues; s.shadingChecks) {
			line += fmt::format("; {} resident shading rows checked, {} never sampled{}{}", s.shadingChecks, s.shadingUnsampled,
				s.shadingUnsampled ? " <- UNSAMPLED; first: " : " <- OK", s.shadingUnsampled ? s.shadingFirst : std::string());
			s.shadingChecks = s.shadingUnsampled = 0;
			s.shadingFirst.clear();
		}
		// The built-in row sets, then the registered ones.
		line += "\n[DCLF] frame values' buffers:";
		const auto buffers = FrameValues::Get().TakeBufferStats();
		for (std::size_t b = 0; b < buffers.size(); ++b)
			line += fmt::format("{} {} {:.1f} runs ({:.1f} KB) a frame", b ? ";" : "", buffers[b].name, buffers[b].runs / n, buffers[b].bytes / n / 1024.0);
		return line;
	}

	std::string FrameDataLine()
	{
		auto taken = FrameData::Take();
		if (!taken.frames)
			return {};
		const double n = static_cast<double>(taken.frames);
		std::vector<std::pair<const std::string*, FrameData::Counts>> sorted;
		std::uint64_t total = 0, writes = 0;
		for (const auto& [where, c] : taken.counts) {
			sorted.emplace_back(&where, c);
			total += c.bytes;
			writes += c.writes;
		}
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
		auto line = fmt::format("[DCLF] frame data through the render thread: {:.1f} KB a frame in {:.0f} writes over {} frames; by where:", total / n / 1024.0,
			writes / n, taken.frames);
		for (const auto& [where, c] : sorted)
			line += fmt::format(" {} {:.2f} KB ({:.1f} writes);", *where, c.bytes / n / 1024.0, c.writes / n);
		line.pop_back();
		return line;
	}
}
