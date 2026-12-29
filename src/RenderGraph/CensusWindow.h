#pragma once

#include <cstdint>

namespace RenderGraph::CensusWindow
{
	enum class Kind : std::uint8_t
	{
		World,
		Menu,
		Loading,
		Map,
	};

	/** @brief What the game shows now, from State's menu flags. Render owner. */
	Kind Current();
}
