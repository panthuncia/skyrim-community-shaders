#pragma once

// The step being staged: the step groups read its rows, shader and geometry here. No engine state is applied for a step.

#include "EnginePorts/Constants/EngineConstants.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	/** @brief Arms NativeSteps for one step. The caller sets the rows, sprite, masks or flow source. Leaving clears the flow source and the masks. */
	class ArmedStep
	{
	public:
		ArmedStep(std::size_t a_effect, const RE::BSImagespaceShader* a_shader);
		~ArmedStep();
		ArmedStep(const ArmedStep&) = delete;
		ArmedStep& operator=(const ArmedStep&) = delete;
	};

	namespace StepSource
	{
		/** @brief Rows with no ring chunk yet, and no sprite. */
		void SetRows(const NativeSteps::Rows& a_rows);

		/**
		* @brief An input of a loaded-texture step: an engine target in a_target, else a loaded texture in a_view. From a face tint bake's masks,
		* else the effect's texture list.
		*/
		void SlotSource(std::uint32_t a_slot, std::int32_t& a_target, ID3D11ShaderResourceView*& a_view);

		/** @brief Filled by BuildShape or BuildSpriteFrom. */
		struct Geometry
		{
			const void* shape = nullptr;  // BSGraphics::TriShape
			std::uint32_t triangles = 0;
		};
		Geometry DrawGeometry();

		/** @brief A lens flare sprite's t0, as SlotSource. */
		void SpriteTexture(std::int32_t& a_target, ID3D11ShaderResourceView*& a_view);

		/** @brief A lens flare sprite's PerGeometry. Returns why it has none (a NoPass tap error), or null. */
		const char* SpriteConstants(Constants::Location& a_pixel, Constants::Location& a_vertex);

		/**
		* @brief Sets a_pending's rows, and for a draw CS's FrameBuffer (and the vertex count of a render-size quad). a_blocks holds their ring
		* chunks. a_spec is the step's spec in the build the frame runs, or null for a copy. Missing constants are fatal.
		*/
		void StepConstants(Pending& a_pending, std::vector<std::shared_ptr<const void>>& a_blocks, const Spec* a_spec, std::size_t a_effect);
	}
}
