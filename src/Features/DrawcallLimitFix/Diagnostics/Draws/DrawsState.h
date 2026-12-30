#pragma once

// DrawsState: the draw observers' state between hook points. Render thread unless noted.

#include "ColourCopies.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/ParityCounter.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Render/Internal.h"

namespace DCLF::Diagnostics
{
	/** @brief A geometry's name for the log, "?" without one. */
	inline const char* GeometryName(const RE::BSGeometry* a_geometry) { return a_geometry ? a_geometry->name.c_str() : "?"; }

	struct DrawsState
	{
		static DrawsState& Get()
		{
			static DrawsState state;
			return state;
		}

		BuildDrawsLatch colourLatch{};  // the colour commit's last culling latch

		// Resident slots whose shading row no producer sampled (written 0) at two checks running.
		struct FrameValuesParity
		{
			std::uint64_t shadingChecks = 0, shadingUnsampled = 0;
			std::string shadingFirst;
		} frameValues;
		// The resident slots unsampled at the last check (kept across the report's reset of frameValues).
		std::vector<std::uint8_t> shadingUnsampledBefore;

		// Kept store checks, each run on its store's thread.
		struct Kept
		{
			ParityCounter objects, geometry, drawBound, shadow;
			// Inputs the kept shadow build lacks, by reason, with the first of each.
			std::map<std::string, std::uint64_t> shadowMissingBy;
			std::map<std::string, std::string> shadowMissingFirst;
			// Extras rows as built, for the newest version and its predecessor.
			ankerl::unordered_dense::map<std::uint64_t, std::vector<float>> extrasMirrors;
			ParityCounter extras;
			// Differing rows in blocks no live object owns. They are never read, so not compared.
			std::uint64_t extrasFreedRows = 0;
		} kept;
		// The lease check's work since the last report. Its threads are the snapshot builder's and the render thread.
		struct Leases
		{
			std::atomic<std::uint64_t> posts{ 0 }, geometryRows{ 0 }, meshRows{ 0 };
		} leases;
	};
}
