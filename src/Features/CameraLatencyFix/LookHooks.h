#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
* @brief Who else hooks the code Camera Latency Fix depends on, for the diagnostic capture (late-look.txt's [hooks] section).
*
* Late look predicts the game's camera from look input with the game's own gains, so a plugin that reshapes look input, moves the
* camera itself or changes when PlayerCharacter::Update runs breaks the prediction or locks it. The scan names those plugins:
* - Camera Latency Fix's own hooks: whether each still holds its site, and where it calls on to (another plugin hooked first).
* - The camera states', look handler's, player controls', movement agent's, mouse device's and PlayerCharacter's vtables: every
*   slot another module replaced.
* - Every game function those slots and the input poll reach: an entry detour, and rel32 calls or jumps inside the function (its
*   unwind range) that lead into another module.
*/
namespace CameraLatency::LookHooks
{
	/** @brief One of Camera Latency Fix's own hooks. */
	struct OwnHook
	{
		std::string_view name;
		std::uintptr_t site = 0;      // the vtable slot's address, or the rel32 CALL or JMP written
		bool slot = false;            // a vtable slot (else a rel32 branch)
		std::uintptr_t next = 0;      // what the thunk calls on to
	};

	/**
	* @brief Whether a_site still holds the engine's rel32 branch: a_opcode (0xE8 for a call, 0xE9 for a jump) to the game's own code.
	* Otherwise logs a_name and the module that patched it.
	*/
	bool IsEngineBranch(std::string_view a_name, std::uintptr_t a_site, std::uint8_t a_opcode);

	/** @brief The scan's report lines. Reads code and vtables only, so any thread, after the hooks are installed. */
	std::vector<std::string> Lines();
}
