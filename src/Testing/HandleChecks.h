#pragma once

#include <string_view>

/**
 * @brief Checks of the tripwire handles that only a running game can make, part of the test command "foreignapi": reference counts from
 * several threads, and the engine's context after another plugin patched it.
 */
namespace Testing::HandleChecks
{
	/** @brief Main thread. a_expect takes each check: whether it held, the call it is about and what is wrong otherwise. */
	void Run(void (*a_expect)(bool a_ok, std::string_view a_call, std::string_view a_what));
}
