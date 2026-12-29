#pragma once

#include "EnginePorts/Constants/EngineConstants.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "Globals.h"
#include "State.h"

#include <array>
#include <cstdint>
#include <utility>

namespace RenderGraph::Engine::ImageSpace
{
	/** @brief A step's rows and sources. The engine's Render does not run. */
	namespace NativeSteps
	{
		/** @brief What a step reads of PerFrame (FrameBuffer, c0-c44). */
		inline constexpr std::uint32_t kFrameBytes = static_cast<std::uint32_t>(sizeof(globals::FrameBuffer));

		/** @brief PerGeometry (PS b2) as the engine's SetupGeometry writes it, and which rows it writes. */
		struct Rows
		{
			std::array<std::byte, 1024> bytes{};
			std::uint32_t size = 0;                  // 0: no PerGeometry
			std::array<std::uint8_t, 64> offsets{};  // each written row's offset in floats
			std::uint32_t count = 0;
		};

		struct State
		{
			ID3D11ShaderResourceView* flowSource = nullptr;                           // a flow copy's source
			const std::array<ID3D11ShaderResourceView*, kMaxSlots>* masks = nullptr;  // a face tint bake's mask views (StageFaceTint)
			Rows rows;
			const RE::BSImagespaceShader* shader = nullptr;  // the step's shader, while armed
			struct Sprite
			{
				Rows vertex;
				const void* shape = nullptr;  // BSGraphics::TriShape
				std::uint32_t triangles = 0;
				ID3D11ShaderResourceView* view = nullptr;  // a loaded texture, unwrapped
				std::int32_t target = -1;                  // or an engine target
			} sprite;
			// The rows where the ripples' draw already put them in the ring. Null to upload rows.
			Constants::Location rowsAt;
			std::size_t effect = 0;
			// Uploaded last, reused while they do not change.
			std::array<std::byte, kFrameBytes> frame{};
			Constants::Location frameAt;
			std::uint64_t frameAtFrame = ~0ull;
		};

		State& Get();

		/**
		* @brief An input from the effect's texture list, as the generic SetupGeometry binds it (texture a_slot + 1, AE 107486): an engine target in
		* a_target, else a loaded texture (unwrapped) in a_view. False for a depth texture, which the list names by its own index. A loaded texture
		* is checked first: RenderEffect's texture form (99029 / 105680) leaves that index at 0.
		*/
		bool SlotTexture(const RE::BSImagespaceShader& a_shader, std::uint32_t a_slot, std::int32_t& a_target, ID3D11ShaderResourceView*& a_view);

		/** @brief Its table places the param's rows. */
		const RE::BSGraphics::PixelShader* PixelShaderOf(const RE::BSImagespaceShader& a_shader);

		/** @brief BuildRows from the param's +0x40 group: a_rows float4 rows at a_constants. Any thread: it and BuildRows only write a_out. */
		const char* BuildRowsFrom(const RE::BSImagespaceShader& a_shader, const float* a_constants, std::uint32_t a_rows, Rows& a_out);

		/**
		* @brief The rows the generic SetupGeometry (AE 107729) copies into PS b2: the param's pixel constants (+0x40), one float4 per name the
		* shader lists (+0x160), each at its offset in the shader's table. None when the shader's +0x1A0 is set.
		*/
		const char* BuildRows(const RE::BSImagespaceShader& a_shader, const void* a_param, Rows& a_out);

		/**
		* @brief A lens flare sprite's draw as the generic SetupGeometry (AE 107729) makes it into an output of a_output's size: VS b2 row table[0] =
		* (0, 0, 0.5 / width, 0.5 / height), then rows 1 to n - 1 (n at +0x148) from a_constants (a_rows float4 rows, the param's +0x30 group).
		* a_view is slot 0's raw view.
		*/
		const char* BuildSpriteFrom(const RE::BSImagespaceShader& a_shader, const std::pair<float, float>& a_output, const float* a_constants, std::uint32_t a_rows,
			const void* a_geometry, std::int32_t a_target, ID3D11ShaderResourceView* a_view, State::Sprite& a_out);

		/** @brief The TriShape's renderer data and its whole index range. */
		const char* BuildShape(const void* a_geometry, State::Sprite& a_out);

		/** @brief CS's FrameBuffer, uploaded again only when it changed. */
		Constants::Location FrameLocation();
	}
}
