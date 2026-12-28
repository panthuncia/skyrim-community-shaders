#pragma once

#include <cstddef>
#include <cstdint>

namespace SceneRenderer::Draws
{
	/**
	 * @brief The place of a recording among an epoch's (RevisionRecordings): own variant a_variant of a_variants, where only the hosted
	 * epochs in a_drawn record work. The own variants run fastest, then one set of them per subset of absent hosted epochs, with
	 * the lowest hosted epoch as the lowest bit. RequestRecordings (Assemble.cpp) makes them in this order.
	 */
	constexpr std::size_t RecordingIndex(std::uint32_t a_hosted, std::size_t a_variants, std::size_t a_variant, std::uint32_t a_drawn)
	{
		std::size_t absent = 0, dimension = 0;
		for (std::uint32_t rest = a_hosted; rest; rest &= rest - 1, ++dimension)
			if (!(a_drawn & rest & (0u - rest)))
				absent |= std::size_t(1) << dimension;
		return a_variant + a_variants * absent;
	}
}
