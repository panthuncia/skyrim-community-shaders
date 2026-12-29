#pragma once

// The checks of a test that runs to its end: main returns whether any failed.

#include <atomic>
#include <cstdio>

inline std::atomic<int> failures = 0;

inline void Check(bool a_ok, const char* a_what)
{
	if (!a_ok) {
		std::printf("FAILED: %s\n", a_what);
		++failures;
	}
}
