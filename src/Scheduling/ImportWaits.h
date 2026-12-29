#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The blocking system calls of the game and its plugins, seen by EngineTrace: while a capture records, their imports go through functions of CS's that time
// them, in the game, every module outside the Windows folder and the C++ runtime (a std::mutex waits inside msvcp140).
//
// Not seen: calls through a pointer from GetProcAddress, delay-loaded imports, waits inside Windows' own modules (a driver, D3D, a window message), and
// locks that spin without a system call.

namespace Scheduling::ImportWaits
{
	struct Report
	{
		std::uint32_t modules = 0;  // modules with a swapped import
		std::uint32_t imports = 0;
		std::uint32_t failed = 0;          // imports that could not be written, and modules that could not be read
		std::vector<std::string> foreign;  // "module: function, held by module": left alone
		std::uint32_t left = 0;            // imports that kept our function, since another hook wrote there meanwhile
		double swapMs = 0.0, restoreMs = 0.0;
	};

	/** @brief Swaps the imports in. a_go is asked between modules; once it says no, the rest stay as they are. Blocks: a worker. */
	void Swap(bool (*a_go)());
	/** @brief Blocks: a worker. */
	void Restore();
	bool In() noexcept;
	/** @brief The last Swap and Restore. The worker that ran them, or a later one. */
	Report LastReport();
}
