#pragma once
#include <array>

namespace PhysicalLensGhostWave
{
#ifndef PHYSICAL_LENS_GHOST_WAVE_SIZE
#	define PHYSICAL_LENS_GHOST_WAVE_SIZE 512
#endif
	inline constexpr unsigned Size = PHYSICAL_LENS_GHOST_WAVE_SIZE;
	struct Parameters
	{
		std::array<float, 4> aperture{}, surface{};
		std::array<unsigned, 4> stage{};
	};
}
