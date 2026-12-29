#pragma once

// The main draw passes' pipeline statistics (PassStats) for the diagnostic capture, which includes this without the render headers.

#include <array>
#include <atomic>
#include <cstdint>

namespace SceneRenderer::PassStatsCapture
{
	/** @brief While a capture records. The passes then record statistics, as under CS_DCLF_PASS_STATS. */
	inline std::atomic<bool> active{ false };

	/** @brief In PassStats::Kind's order. */
	inline constexpr std::array<const char*, 4> kKindNames = { "depth", "depth phase two", "colour", "decals" };

	/** @brief In PassStats' order. */
	inline constexpr std::array<const char*, 4> kFieldNames = { "ia_vertices", "ia_primitives", "vs_invocations", "ps_invocations" };

	/** @brief Every run's last results, summed by kind. */
	struct Sample
	{
		bool available = false;                              // the query pool exists
		std::array<std::array<std::uint64_t, 4>, 4> sums{};  // [kind][field]
		std::array<std::uint32_t, 4> runs{};                 // the runs summed, per kind
		std::array<std::uint32_t, 4> notRun{};               // ranges the GPU has not run since the last sample
		// Since the session started: the recordings that resolve each kind's queries, the run ranges handed out, and the runs refused one.
		std::array<std::uint32_t, 4> recorded{};
		std::uint32_t rangesUsed = 0, rangesRefused = 0;
	};

	/** @brief Any thread. */
	Sample Read();
}
