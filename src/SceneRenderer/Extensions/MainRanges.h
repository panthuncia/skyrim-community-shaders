#pragma once

// The second pass's ranges in draw order. A slot nobody registers is never drawn.

#include "SceneRenderer/Api/MainRanges.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace SceneRenderer::Extensions
{
	inline constexpr std::size_t kMainRangeSlots = static_cast<std::size_t>(Api::MainRangeSlot::Count);

	struct MainRangeEntry
	{
		std::uint32_t slot = 0;
		std::string colourRange;  // the full nvperf range name
		bool depthPrepass = false;
		Api::ObjectClass objectClass = Api::ObjectClass::Count;
	};

	struct MainRangeTable
	{
		std::vector<MainRangeEntry> drawn;
		bool anyDepthPrepass = false;
	};

	void ResolveMainRanges(const std::array<Api::MainRangeContribution, kMainRangeSlots>& a_registered);
	const MainRangeTable& MainRanges();

	struct HeldGroupEntry
	{
		Api::ClassifyInputId heldWhile;
		std::uint32_t group = 0;  // its slot's terrain group bits: 1 for Appended0, 2 for Appended1
		std::uint64_t propertyFlags = 0;
	};
	// In registration order. The first whose flags match takes the object.
	std::span<const HeldGroupEntry> HeldGroups();

	// A null graph means none.
	struct NearTwinEntry
	{
		std::string name, resource;
		decltype(Api::NearTwinContribution::nearTest) nearTest = nullptr;
		decltype(Api::NearTwinContribution::graph) graph = nullptr;
	};
	const NearTwinEntry& NearTwin();
}
