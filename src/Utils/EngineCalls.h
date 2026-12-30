#pragma once

#include <atomic>
#include <cstdint>

namespace Util
{
	/** @brief What a counting stub at a_callSite calls on to, or 0 where there is no stub. */
	using CallStubTarget = std::uintptr_t (*)(std::uintptr_t a_callSite);

	/** @brief Set by a diagnostic that puts its own stubs at engine call sites, so EngineCallTarget looks past them. */
	inline constinit std::atomic<CallStubTarget> g_callStubTarget{ nullptr };

	/** @brief Where the rel32 CALL at a_callSite leads, past a diagnostic's counting stub, for CS code that runs what is hooked there. 0 without a call. */
	inline std::uintptr_t EngineCallTarget(std::uintptr_t a_callSite) noexcept
	{
		if (const auto stubTarget = g_callStubTarget.load(std::memory_order_acquire))
			if (const auto target = stubTarget(a_callSite))
				return target;
		if (*reinterpret_cast<const std::uint8_t*>(a_callSite) != 0xE8)
			return 0;
		return a_callSite + 5 + *reinterpret_cast<const std::int32_t*>(a_callSite + 1);
	}
}
