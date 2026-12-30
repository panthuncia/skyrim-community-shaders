#pragma once

#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/DisplacementSlots.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"

#include <array>
#include <cstdint>

namespace RenderGraph::Engine::ImageSpace
{
	/** @brief What the start steps' registration is a function of (StepGroup). */
	struct StartKey
	{
		std::uint32_t displacementSize = 0, flowCopySize = 0;
		std::uint64_t flowMap = 0;
		std::uint32_t effects = 0, states = 0;
		Frame::Vars::Extent2D display{};  // the underwater mask is display-sized
		friend bool operator==(const StartKey&, const StartKey&) = default;
	};

	using StartBuild = StepBuild<StartKey, 1>;

	/**
	* @brief The displacement's passes run in slots, one after another. A slot has a texture offset, a ripple and a heightmap pass, in that order,
	* which write its texture of the pair and read the other. The slots alternate, so any sequence of steps finds its passes in order.
	* A heightmap step is 25 ms of play, so an update needs a few. What does not fit waits for the next render.
	*/
	inline constexpr std::uint32_t kDisplacementSlots = 16;
	constexpr std::int32_t DisplacementSlotTarget(std::uint32_t a_slot)
	{
		return static_cast<std::int32_t>(SlotWritesSecond(a_slot) ? RE::RENDER_TARGET::kWATER_DISPLACEMENT_SWAP : RE::RENDER_TARGET::kWATER_DISPLACEMENT);
	}

	enum class StartOutcome : std::uint8_t
	{
		Staged,
		Waits,    // no pass for it yet, or a flow copy's source is still loading
		Dropped,  // a tap error says why
	};

	struct StartSteps
	{
		StepGroup<StartBuild> group;
		WorldScope scope = WorldScope::None;
		std::uint32_t slot = 0;   // a displacement step's, set before TakeStartStep
		std::uint32_t quads = 1;  // the ripples of its one draw, set with it
		StartOutcome outcome = StartOutcome::Waits;
		bool maskDrawn = false;   // the underwater mask was drawn and not cleared (NativePost)
		std::uint16_t flows = 0;  // the flow copies in the frame so far
		std::uint64_t frame = UINT64_MAX;
	};

	StartSteps& Start();

	/** @brief Setup. */
	void DeclareStartSteps();

	/**
	* @brief Stages the step, matched by effect and its displacement slot or instance number. A step past the build's instances, or with no pass, is
	* a mismatch unless the engine draws for newer variables. StartSteps::outcome says what became of it.
	*/
	void TakeStartStep(std::size_t a_effect, std::array<std::uint32_t, 3> a_groups);
}
