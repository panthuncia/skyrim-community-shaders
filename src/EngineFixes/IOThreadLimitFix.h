#pragma once

#include "EngineFix.h"

/**
 * @brief Lets more than 17 threads use the engine's queue of file loads.
 *
 * IOManager keeps its tasks in a lock-free map. A thread gets a slot there the first time it uses the map, and the slot is
 * never given back, also not when the thread ends. The engine makes 17 slots, enough for its own threads. A plugin that queues
 * loads from a thread pool takes one for each of its threads. The next thread after the last slot gets a null pointer, which
 * the engine writes through: the crash is in whichever thread came late, often one that has nothing to do with the plugin.
 * The queue of finished tasks has the same limit. Both are made with more slots here; an unused slot costs a few bytes.
 */
struct IOThreadLimitFix : EngineFix
{
	std::string GetName() override { return "IO Thread Limit Fix"; }

	void Install() override;

	/**
	 * @brief Test: a_threads new threads each look up a task that does not exist, and so take a slot each.
	 * @return False when a thread would get no slot, or before the game made its IOManager; no thread is started then.
	 */
	static bool TakeSlots(std::uint32_t a_threads);
};
