#pragma once

// PortalPrograms.hlsli's evaluation on the CPU, for the CPU-driven pipeline. Same arithmetic and comparisons as the shader.
// A producer invariant failure rejects the bound, as the GPU does. Any thread. Reads only the words it is given.
// It includes nothing of the engine, so tests/DrawcallLimitFixCPU/PortalProgramsCpuTests.cpp can compare it with PortalBytecode::Run.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace DCLF::Portals
{
	// The node flags the test reads (NiAVObject::Flag): kAlwaysDraw, kPreProcessedNode, kNotVisible. PortalPrograms.hlsli has the same.
	inline constexpr std::uint32_t kPortalNodeAlwaysDraw = 1u << 11;
	inline constexpr std::uint32_t kPortalNodePreprocessed = 1u << 12;
	inline constexpr std::uint32_t kPortalNodeNotVisible = 1u << 20;

	/** @brief The words at a span's offset, 0 past its end (a malformed stream then fails the walk's checks, never reads outside). */
	struct CheckedWords
	{
		std::span<const std::uint32_t> words;
		std::uint32_t operator[](std::size_t a_at) const { return a_at < words.size() ? words[a_at] : 0u; }
		float Float(std::size_t a_at) const { return std::bit_cast<float>((*this)[a_at]); }
	};

	/**
	 * @brief PortalPrograms.hlsli's PortalTest on the CPU for the main camera's programs, at word 0: 1 in view, 0 culled, -1 no program.
	 * a_nodeFlags holds the kPortalNode bits. A member's query passes 0.
	 */
	int PortalTestCpu(std::span<const std::uint32_t> a_programs, std::uint32_t a_program, const float a_centre[3], float a_radius, std::uint32_t a_nodeFlags);

	/** @brief One program's compound test alone, for the programs that start at word a_base: no view planes, room flags or cull mode. */
	bool PortalProgramWalk(std::span<const std::uint32_t> a_words, std::size_t a_base, std::uint32_t a_program, const float a_centre[3], float a_radius);

	/**
	 * @brief PortalTestCpu over a_count bounds of one program, in chunks of 16 with the widest vectors the CPU has.
	 * The encoder writes every program in forward topological order (PortalBytecode::Lower), which this relies on.
	 */
	void PortalTestCpuBatch(std::span<const std::uint32_t> a_programs, std::uint32_t a_program, const float* a_x, const float* a_y, const float* a_z, const float* a_r,
		const std::uint16_t* a_lanes, std::uint32_t a_count, std::uint8_t* a_rejected);
}
