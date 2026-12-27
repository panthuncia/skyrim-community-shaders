#pragma once

#include <cstdint>

namespace Util
{
	/**
	* @brief The function the CALL at a_callSite leads to: the hooks chained there, then the engine's function. For CS code that calls
	* through an engine call site itself, to run what is hooked there. a_callSite must hold a rel32 CALL.
	*/
	inline std::uintptr_t EngineCallTarget(std::uintptr_t a_callSite) noexcept
	{
		return a_callSite + 5 + *reinterpret_cast<const std::int32_t*>(a_callSite + 1);
	}
}
