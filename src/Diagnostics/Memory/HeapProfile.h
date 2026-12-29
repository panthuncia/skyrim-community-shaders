#pragma once

// Whose code holds the process's memory, for development: with the switch CS_MEMORY_PROFILE=1, the allocators' entry points are hooked, and
// about one allocation in every 256 KB is kept with its call stack until it is freed. The sums are estimates, good to a few percent for
// anything above some tens of megabytes. Reservations of a megabyte and more are all kept. Without the switch nothing is hooked.
//
// The hooks: Windows' heaps (malloc and new of CS and of the plugins), the engine's MemoryManager (which Engine Fixes hands to TBB's
// allocator), and VirtualAlloc. What was allocated before a hook came in is not known. The engine's scrap heaps and small pools show up as
// what they take from the three.

#include <cstdint>
#include <string>

namespace Diagnostics::Memory::Profile
{
	/** @brief At plugin load: Windows' heaps and VirtualAlloc. */
	void Install();
	/** @brief kPostPostLoad: the engine's allocator, once Engine Fixes put its own in place. */
	void InstallGame();

	/** @brief Whether the hooks are in. */
	bool On();

	/** @brief The stack that reserved a_base, "module+offset" separated by ';', innermost first. Empty when it is not known. */
	std::string RegionStack(std::uintptr_t a_base);

	/**
	 * @brief What is allocated now, as memory-profile.tsv: a row for each module and source, then one for each call stack, largest first.
	 * tools/capture/memory.py names the functions and compares two files. A worker.
	 */
	std::string Tsv();
}
