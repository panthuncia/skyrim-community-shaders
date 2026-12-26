#pragma once

#include <ORGModuleServices/Memory/DeviceHeaps.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
 * @brief VRAM attribution's view of BasicRHI and ORG: the device's memory through BasicRHI's memory budget
 * (VK_EXT_memory_budget), and ORG's allocator by owner label. The readings are ORGModuleServices' (Memory/DeviceHeaps.h); this
 * adds the graph host. The heaps of Vram::Current and texture streaming's budget come from here.
 *
 * Without the render graph every call returns nothing.
 */
namespace Vram::GraphMemory
{
	using Segment = org::services::memory::HeapSegment;
	using Heaps = org::services::memory::DeviceHeaps;
	using Owner = org::services::memory::AllocationOwner;

	/** @brief The device's two segment groups. Any thread. Both invalid without the render graph. */
	Heaps ReadHeaps();

	/** @brief Every owner label with live allocations; an empty label is ORG's own. Any thread. Empty without the render graph. */
	std::vector<Owner> ReadOwners();

	/** @brief The bytes of every allocation that asked for video memory and was placed in system memory. Any thread. */
	std::uint64_t SpilledBytes();

	/**
	 * @brief The owner path VRAM attribution files a label under. Labels are owner paths already ("Game/Textures/landscape"); an
	 * empty label is "ORG/Allocator".
	 */
	std::string OwnerPath(std::string_view a_label);
}
