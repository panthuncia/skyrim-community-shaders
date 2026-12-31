#pragma once

// Whose code holds the process's memory, for development. With the switch CS_MEMORY_PROFILE=1, Windows' heaps (malloc and new of CS and
// of the plugins), the engine's MemoryManager and VirtualAlloc are hooked. About one allocation in every 256 KB is kept with its call
// stack until it is freed, and every reservation of a megabyte or more. The sums are estimates, good to a few percent above some tens of
// megabytes. The engine's scrap heaps and small pools show up as what they take from the three.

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

	/** @brief memory-profile.tsv: a row for each module and source, then one for each call stack. Read by tools/capture/memory.py. A worker. */
	std::string Tsv();
}
