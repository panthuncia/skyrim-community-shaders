#pragma once

#include <cstdint>

namespace Util
{
	/** @brief Where the rel32 CALL at a_callSite leads, for CS code that runs what is hooked there. */
	inline std::uintptr_t EngineCallTarget(std::uintptr_t a_callSite) noexcept
	{
		return a_callSite + 5 + *reinterpret_cast<const std::int32_t*>(a_callSite + 1);
	}
}
