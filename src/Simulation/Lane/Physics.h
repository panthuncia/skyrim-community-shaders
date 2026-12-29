#pragma once

#include <cstdint>
#include <string_view>

/**
 * @brief The Havok world split.
 *
 * - The input set: keyframed-body drives from any thread but the stepping one are kept and applied at the next step's start, so each uses the
 *   step time of the step that integrates it.
 * - The tail's step: in an overlapped lane step the Havok step heads the tail (Simulation::Lane) and starts once the next main pass's player
 *   phase has ended. The player phase, the main tick and the step proper never run beside each other. Without it (few CPUs, or an unchecked
 *   Havok plugin, Compat::UncheckedHavokMods) each lane step runs whole inside its pass.
 *
 * Contact results written on the step's thread (the player's water state, collision damage and trap hits, telekinesis contacts) reach game code
 * at the join, up to one lane period later than without the lane.
 */
namespace Simulation::Physics
{
	/** @brief Decided at kDataLoaded: the split is installed and no unchecked Havok plugin is loaded. Any thread. */
	bool TailStepAllowed() noexcept;

	/** @brief Main thread: the player phase of a pass begins. Waits for the tail's running step, and none starts until FrontEnd. */
	void FrontBegin() noexcept;

	void FrontEnd() noexcept;

	/** @brief Main thread: a join waits for the tail, whose step may then start at once. */
	void JoinBegin() noexcept;

	void JoinEnd() noexcept;

	/** @brief The Cell animations job's thread: waits until the step may start. */
	void StepWindowOpen() noexcept;

	/** @brief The Cell animations job's thread: ends the step's hold if the step did not. */
	void StepWindowClose() noexcept;

	/** @brief Main thread, in the lane's join: the collision damage drain the tail's step held back. */
	void AtJoin();

	/** @brief Main thread: begins a short read of Havok state. False while a step runs, and the caller keeps what it read last. */
	bool QuietBegin() noexcept;

	void QuietEnd() noexcept;

	/**
	 * @brief Main thread: a plugin's work with the Havok world begins (Compat/Precision.h). Waits for the tail's running step, and none starts until
	 * PluginEnd. False, with no PluginEnd to call, when no step can run in the tail.
	 */
	bool PluginBegin(std::uint64_t& a_waitedNs) noexcept;

	void PluginEnd() noexcept;

	/** @brief Main thread: it sleeps in the update-rate cap until IdleEnd, so a tail step held for a player phase may start. */
	void IdleBegin() noexcept;
	void IdleEnd() noexcept;

	/** @brief Waits until no step runs on another thread. True if it waited. Any thread. */
	bool WaitStepEnd() noexcept;

	/** @brief Whether the counters count: from the start to the first test mark, then for 10 s after each. Any thread. */
	bool InSegment() noexcept;

	/** @brief At plugin load, before Simulation::Lane::Install. Fatal when a hook cannot be installed. */
	void Install();

	/** @brief At kDataLoaded. */
	void OnDataLoaded();

	/** @brief Main thread, right after a lane step's bhkWorld::SetFrameDelta call: records the step's time inputs. */
	void OnLaneStepTime() noexcept;

	/** @brief Main thread: logs the segment's counters and starts a new segment. */
	void Mark(std::string_view a_label);
}
