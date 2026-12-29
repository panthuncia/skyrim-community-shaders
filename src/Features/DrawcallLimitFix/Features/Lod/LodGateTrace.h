#pragma once

// The diagnostic capture's record of the LOD gates, written as water/lod-gates.csv (Features/Water/Diagnostics/WaterShapes.h). A gate
// that stays open keeps its incoming blocks hidden, the terrain blocks' LOD water too.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <atomic>
#include <cstdint>
#include <string>

namespace DCLF::Features::Lod::Gates
{
	struct LodGate;
}

namespace DCLF::Features::Lod::Gates::Trace
{
	namespace Detail
	{
		inline std::atomic<bool> recording{ false };
	}

	/** @brief True while a capture's window records. Any thread. */
	inline bool Active() { return Detail::recording.load(std::memory_order_relaxed); }

	/** @brief Drops an earlier recording. Any thread. */
	void Begin();

	/** @brief Scene lane, at the end of each settle, while Active. */
	void NoteGate(std::uint64_t a_token, const LodGate& a_gate);
	/** @brief Scene lane: the gate's outcome retired it. a_forced: released without a flip. */
	void NoteRetired(std::uint64_t a_token, bool a_forced);

	struct GateView
	{
		bool known = false;
		bool open = false, flipped = false, retired = false, forced = false;
		double ageMs = 0.0;  // from its opening to the window's end, or to its flip
		std::uint32_t pending = 0, unmirrored = 0;
	};
	/** @brief Any thread, after End. */
	GateView View(std::uint64_t a_token);

	/** @brief Stops recording and returns the CSV, a row per gate. Empty when none ran. Any thread. */
	std::string End();
}
