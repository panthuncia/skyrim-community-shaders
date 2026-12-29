#pragma once

// The pipeline lane's part of each draw family's slot, below the render layer, whose FamilySlots.h has the rest.

#include "SceneRenderer/Api/DrawFamilies.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace SceneRenderer
{
	inline constexpr std::size_t kDrawFamilyLanes = static_cast<std::size_t>(Api::DrawFamily::Count);

	struct DrawFamilyLaneSlot
	{
		Api::DrawFamily family;
		std::uint32_t forwardFlags;  // 0 for no faces
		std::uint64_t stageKeyBit;   // free of the other fields of a stage key (StageKeyOf checks)
		bool pulled;
		std::uint64_t forwardProgramId;  // ~0 - family
	};
	inline constexpr std::array<DrawFamilyLaneSlot, kDrawFamilyLanes> kDrawFamilyLaneSlots = { {
		{ Api::DrawFamily::TreeInstances, 2u, 1ull << 36, true, ~0ull - 0 },
		{ Api::DrawFamily::Grass, 0u, 1ull << 38, true, ~0ull - 1 },
	} };
	static_assert(kDrawFamilyLaneSlots[static_cast<std::size_t>(Api::DrawFamily::TreeInstances)].family == Api::DrawFamily::TreeInstances &&
					  kDrawFamilyLaneSlots[static_cast<std::size_t>(Api::DrawFamily::Grass)].family == Api::DrawFamily::Grass,
		"kDrawFamilyLaneSlots is by family");

	constexpr const DrawFamilyLaneSlot& DrawFamilyLaneSlotOf(Api::DrawFamily a_family) { return kDrawFamilyLaneSlots[static_cast<std::size_t>(a_family)]; }

	/** @brief Count for a Lighting key. */
	constexpr Api::DrawFamily ForwardFamilyOf(std::uint32_t a_flags)
	{
		for (const auto& slot : kDrawFamilyLaneSlots)
			if (a_flags & slot.forwardFlags)
				return slot.family;
		return Api::DrawFamily::Count;
	}
}
