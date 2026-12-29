#pragma once

// What the main camera's cull reads besides the frustum, from a walk a feature (Features/Portals) makes after Main::Update's own.
// Each fade root gets an index into the feature's programs, which only the GPU cull shaders decode.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace SceneRenderer::Api
{
	class RootProgramsJudge;
	class CullBindingSelect;

	/**
	 * @brief The main camera's cull input. One registration only: without it DCLF owns no scene entry (Handoff/EntryOwnership).
	 *
	 * - noProgram: the program for a root culled by the frustum alone, and for a root without a node.
	 * - programsVersion: render thread, per depth commit. Changes whenever judge's answers may have.
	 * - judge: render thread. Assigns every root's program in one batch.
	 * - test, programWords: parity only. The GPU's test run on the CPU (1 in view, 0 culled, -1 no program), and the words as encoded now.
	 */
	struct MainCullInputContribution
	{
		std::string_view name;
		std::uint32_t noProgram = ~0u;
		std::uint64_t (*programsVersion)() = nullptr;
		void (*judge)(RootProgramsJudge& a_roots) = nullptr;
		int (*test)(std::span<const std::uint32_t> a_programs, std::uint32_t a_program, const float a_centre[3], float a_radius, std::uint32_t a_nodeFlags,
			std::string& a_why) = nullptr;
		std::span<const std::uint32_t> (*programWords)() = nullptr;
	};

	/**
	 * @brief The buffers Core's cull reads at fixed descriptor words.
	 *
	 * - RootStates: the published states a frame's cull reads. May alternate by frame.
	 * - RootStepStates: the root state step's own rows for this frame, read by the visibility events.
	 * - LightContexts: the frame's portal context atlas for the camera and the strict lights.
	 * - StrictGates: each strict-light gate's verdict per atlas context. ObjectGates has each object's gate.
	 */
	enum class CullBindingSlot : std::uint8_t
	{
		Programs,
		RootPrograms,
		RootRows,
		RootStates,
		RootStepStates,
		RootSeeds,
		RootBounds,
		RootFrame,
		MemberQueries,
		MemberResults,
		LightContexts,
		StrictGates,
		ObjectGates,
		Count
	};

	/** @brief select runs on the render thread per pass or commit, and reads only handles made at scene setup, its pool and the frame. */
	struct CullBinding
	{
		CullBindingSlot slot = CullBindingSlot::Count;
		std::string_view name;
		void (*select)(CullBindingSelect& a_select) = nullptr;
	};
}
