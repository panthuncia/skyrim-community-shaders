#pragma once

// Who holds the process's memory, from a walk of its address space. No allocator is asked and nothing is counted while the game runs: the
// walk reads the first bytes of each allocation, where Windows' heaps, TBB's allocator and mimalloc keep a header, and tells owners by it.

#include <cstdint>
#include <string>
#include <vector>

namespace Diagnostics::Memory
{
	/** @brief One owner's part. Bytes. */
	struct Owner
	{
		std::string name;
		std::string note;  // what the name covers, for a reader who doesn't know the allocators
		std::uint64_t allocations = 0;
		std::uint64_t reserved = 0;      // address space without memory behind it
		std::uint64_t committed = 0;     // what counts against RAM and page file; a module's or a file's pages mostly don't
		std::uint64_t privateBytes = 0;  // of committed, what only this process can use: the commit charge
		std::uint64_t resident = 0;      // in RAM now, 0 when it was not asked for
	};

	/** @brief One allocation: what one VirtualAlloc, mapping or module took. */
	struct Allocation
	{
		std::uintptr_t base = 0;
		std::uint32_t type = 0;     // MEM_PRIVATE, MEM_MAPPED or MEM_IMAGE
		std::uint32_t protect = 0;  // of its first committed region
		std::uint32_t regions = 0;
		std::uint64_t committed = 0, reserved = 0, writeCombined = 0, resident = 0;
		bool guard = false;       // it has a guard page
		std::uint32_t owner = 0;  // index into AddressSpace::owners
	};

	struct AddressSpace
	{
		std::vector<Owner> owners;            // largest first; the last is what no rule names
		std::vector<Allocation> allocations;  // largest first
		std::uint64_t committed = 0, privateBytes = 0, reserved = 0, regions = 0;
		double walkMs = 0.0, residentMs = 0.0;
	};

	/**
	 * @brief Walks the whole address space. a_resident also asks for each page whether it is in RAM. A worker's work: it takes tens of
	 * milliseconds, and a few hundred with a_resident.
	 */
	AddressSpace WalkAddressSpace(bool a_resident);

	/** @brief One of the process's Windows heaps. */
	struct Heap
	{
		std::uintptr_t handle = 0;
		bool process = false;  // the one the C++ runtimes of the game, CS and most plugins share
		bool summed = false;   // false: Windows gave no figures
		std::uint64_t allocated = 0, committed = 0, reserved = 0;
	};

	/**
	 * @brief The process's Windows heaps, largest first. committed less allocated is what freed blocks left behind. Windows walks each heap
	 * under its lock, about 40 ms for a gigabyte, so allocations wait meanwhile: only after a capture's window.
	 */
	std::vector<Heap> SumHeaps();

	/** @brief owners, heaps and totals as memory-owners.json. */
	std::string OwnersJson(const AddressSpace& a_space, const std::vector<Heap>& a_heaps);
	/** @brief The committed memory by type and protection, by module, by owner, and the largest allocations. */
	std::string AddressSpaceCsv(const AddressSpace& a_space);

	/** @brief Both files for a test run or the menu's button, beside the log. Returns the JSON's path, empty on failure. A worker. */
	std::string WriteFiles();
}
