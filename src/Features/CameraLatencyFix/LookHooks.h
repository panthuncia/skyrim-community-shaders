#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
* @brief Who else hooks the code Camera Latency Fix depends on, for the diagnostic capture (late-look.txt's [hooks] section). A plugin that
* reshapes look input, moves the camera itself or changes when PlayerCharacter::Update runs breaks late look's prediction or locks it.
*/
namespace CameraLatency::LookHooks
{
	struct OwnHook
	{
		std::string_view name;
		std::uintptr_t site = 0;  // the vtable slot's address, or the rel32 CALL or JMP written
		bool slot = false;        // a vtable slot (else a rel32 branch)
		std::uintptr_t next = 0;  // what the hook calls on to
	};

	/** @brief Whether a_site is still a_opcode (0xE8 call, 0xE9 jump) into the game's own code. Otherwise logs a_name and who patched it. */
	bool IsEngineBranch(std::string_view a_name, std::uintptr_t a_site, std::uint8_t a_opcode);

	/** @brief The report's lines. Any thread, after the hooks are installed. */
	std::vector<std::string> Lines();
}
