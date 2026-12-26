#include "GrassCacheReadFix.h"

#include "Utils/Switches.h"

#include <atomic>

namespace
{
	constexpr std::uint32_t kEngineBuffer = 0x40000;

	std::atomic<bool> g_logged{ false };  // the first group larger than the engine's buffer was logged

	/** @brief The bytes of the group this thread is reading; 0 outside the constructor. */
	thread_local std::uint32_t groupBytes = 0;

	struct ReadGroup
	{
		static void* thunk(void* a_group, const float* a_center, const float* a_extent, bool a_visible, std::uint32_t a_triangles, std::uint32_t a_count, void* a_stream, std::uint32_t a_shorts)
		{
			const std::uint32_t bytes = a_count * a_shorts * 2;
			if (bytes > kEngineBuffer && !g_logged.exchange(true, std::memory_order_relaxed))
				logger::info("[Engine Fixes] Grass Cache Read: a cached grass group has {} blades ({} bytes), more than the engine's {} byte read buffer",
					a_count, bytes, kEngineBuffer);
			groupBytes = bytes;
			void* const group = func(a_group, a_center, a_extent, a_visible, a_triangles, a_count, a_stream, a_shorts);
			groupBytes = 0;
			return group;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct AllocateReadBuffer
	{
		static void* thunk(RE::ScrapHeap* a_heap, std::size_t a_size, std::uint32_t a_alignment)
		{
			return func(a_heap, std::max<std::size_t>(a_size, groupBytes), a_alignment);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void GrassCacheReadFix::Install()
{
	// mov edx, 40000h; mov r8d, 8; call ScrapHeap::Allocate. The same on SE, AE 1.6 and AE 1.7.
	constexpr auto allocation = REL::make_pattern<"BA 00 00 04 00 41 B8 08 00 00 00 E8">();
	constexpr std::uintptr_t kAllocation = 0xAA;
	constexpr std::uintptr_t kAllocateCall = kAllocation + 11;

	const REL::RelocationID constructor(74607, 76339);
	if (!REL::verify_code(constructor.address() + kAllocation, allocation)) {
		logger::warn("[Engine Fixes] {} not applied: unexpected code at the grass cache's read buffer (another mod or an unverified runtime)", GetName());
		return;
	}
	stl::detour_thunk<ReadGroup>(constructor);
	if (!ReadGroup::func.address())
		return;
	stl::write_thunk_call<AllocateReadBuffer>(constructor.address() + kAllocateCall);
}
