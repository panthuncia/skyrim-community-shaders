#pragma once

#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "RenderGraph/Frame/Variables.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace RenderGraph::Engine::ImageSpace
{
	/** @brief The blend states the steps use. */
	inline constexpr std::array<std::uint32_t, 5> kShapeBlends{ PackBlend(0, 0, 2, 0), PackBlend(5, 0, 2, 0), PackBlend(1, 0, 2, 0), PackBlend(0, 0, 1, 0),
		PackBlend(0, 0, 5, 0) };

	void WaterShapeNow(Frame::Vars::ImageSpaceShape& a_shape);

	/**
	* @brief Render owner. Writes the engine's shape as the EngineImageSpace variable. Called at each event that can change it. A change registers
	* the step clients again at the next revision.
	*/
	void RaiseShape(std::string_view a_writer);

	/** @brief bTAAWater, which the console can change at any time. */
	bool TaaWaterNow();

	/** @brief The game's setting. Frames draw SAO once a revision with it is adopted (SaoDraws). */
	bool SaoWanted();

	Frame::Vars::ImageSpaceShape RaisedShape();

	/** @brief Setup. A missing engine target is fatal. */
	void DeclareSteps();

	/** @brief Reports an ImageSpace draw with no CS pass: fatal in development builds, logged once in release. */
	void NoPassDraw(const RE::BSImagespaceShader* a_shader, bool a_compute, std::string_view a_why);

	std::string_view Ineligible(const void* a_geometry, bool a_geometryEffect);

	/** @brief The batch runs when the outermost scope ends, or with a_keepOpen at the next flush. */
	void EnterScope(bool a_keepOpen = false);

	void LeaveScope();

	/** @brief Runs a_call with a_shader's effect as the current one. a_ineligible says why it can have no step. */
	template <class Call>
	void WithEffect(const RE::BSImagespaceShader* a_shader, std::string_view a_ineligible, Call&& a_call)
	{
		auto& state = IS();
		const auto index = EffectOf(a_shader);
		EffectScope scope{ .effect = index >= 0 ? static_cast<std::size_t>(index) : 0 };
		if (index >= 0 && !kEffects[scope.effect].compute) {
			scope.covered = true;
			scope.refusal = a_ineligible;
		}
		const auto previous = state.current;
		state.current = scope;
		a_call();
		state.current = previous;
	}

	/** @brief The current effect's Render as a CS step, its rows from the param. An effect with no step is an error and draws nothing. */
	void RenderStep(const RE::BSImagespaceShader* a_shader, const void* a_param);
}
