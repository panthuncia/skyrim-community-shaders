#pragma once

// The diagnostic capture's water/ folder: each link that has to move for water to move. summary.txt names what stood still.
// - TESWaterSystem::Update steps the water clock, unless the system is off, told to skip, locked, or the engine's frame counter stood.
// - Its normals entries (TESWaterNormals, one per water form) write one material's scroll each. A material without an entry keeps its
//   scroll. Unified Water's distant tiles are outside the water system, so they move only while a loaded water shares their material.
// - Flowing water moves by the engine's reflection timer instead.
// - DCLF reads the scroll of each drawn material once an update, and each render moves scroll and timer to its own game time.
// These are CPU values only, not what the GPU read. While off, each call costs one relaxed load.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DCLF::Features::Water::Trace
{
	namespace Detail
	{
		inline std::atomic<bool> recording{ false };
	}

	/** @brief Any thread; a relaxed load. */
	inline bool Active() { return Detail::recording.load(std::memory_order_relaxed); }

	/** @brief Drops an earlier recording. Any thread. */
	void Begin();

	/** @brief Stops recording and returns the files, (name, text). Empty when none ran. Any thread. */
	std::vector<std::pair<std::string, std::string>> End();

	/** @brief NormalsScroll0 and 1. */
	using Scroll = std::array<std::array<float, 4>, 2>;

	/** @brief What the game half did with a world update's water. */
	enum class Outcome : std::uint8_t
	{
		NoSystem,    // no water system, or no water culler
		EffectsOff,  // the engine's water effects switch is off
		WaterOff,    // water is toggled off, or the interior has none
		Updated,     // TESWaterSystem::Update was called
		Count
	};

	/** @brief Game thread, before the water update can run. */
	void BeforeUpdate();
	/** @brief Game thread, after it, with the displacement steps it recorded. */
	void AfterUpdate(std::uint64_t a_snapshot, double a_gameTime, Outcome a_outcome, std::size_t a_displacementSteps);

	/** @brief Game thread, once an update after the water update, with the water shapes DCLF draws. They are alive. */
	void OnKick(std::span<const void* const> a_drawn);

	/** @brief The texture transforms' producer: the scroll it sends for a material, which it does not read. */
	void OnProduced(const void* a_material, const Scroll& a_scroll);

	/** @brief Render thread, in the depth commit. */
	void OnRender(float a_timer);
}
