#pragma once

#include <atomic>
#include <cstdint>

namespace Util
{
	/** @brief What a counting stub at a_callSite calls on to, or 0 where there is no stub. */
	using CallStubTarget = std::uintptr_t (*)(std::uintptr_t a_callSite);

	/** @brief Set by a diagnostic that puts its own stubs at engine call sites, so EngineCallTarget looks past them. */
	inline constinit std::atomic<CallStubTarget> g_callStubTarget{ nullptr };

	/**
	* @brief The function the CALL at a_callSite leads to, past a diagnostic's counting stub: the hooks chained there, then the engine's
	* function. For CS code that calls through an engine call site itself, to run what is hooked there. a_callSite must hold a rel32 CALL.
	*/
	inline std::uintptr_t EngineCallTarget(std::uintptr_t a_callSite) noexcept
	{
		if (const auto stubTarget = g_callStubTarget.load(std::memory_order_acquire))
			if (const auto target = stubTarget(a_callSite))
				return target;
		return a_callSite + 5 + *reinterpret_cast<const std::int32_t*>(a_callSite + 1);
	}
}
