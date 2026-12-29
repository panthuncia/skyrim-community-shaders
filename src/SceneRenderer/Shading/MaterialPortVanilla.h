#pragma once

#include <array>
#include <cstdint>

struct ID3D11ShaderResourceView;

namespace SceneRenderer::MaterialPort
{
	/** @brief The render targets SetupMaterial can index (SRVs at AE 411399 + 0x30 * index) in either runtime. */
	inline constexpr std::uint32_t kVanillaRenderTargetCapacity = 116;
	inline std::uint32_t VanillaRenderTargets() { return REL::Module::IsSE() ? 114u : 116u; }

	/**
	 * @brief The per-frame engine sources that SetupMaterial and Community Shaders' hooks on it read. Floats are the engine's own bits.
	 * Extensions/Materials.h forward-declares this, so it must stay a struct.
	 */
	struct VanillaFrame
	{
		bool sampled = false;

		// AE 390937 and AE 391632, which TechniqueDescriptor remaps by.
		std::uint8_t techniqueByte12 = 0;
		std::uint8_t techniqueByte7 = 0;

		// For a plain material at MultiIndexSparkle: the Snow class's default SparkleParams, or zeros.
		bool plainSnowSparkle = true;

		// AE 391006, which Main::Update flips.
		std::uint32_t textureTransformBuffer = 0;
		// Simulation::TextureFlips() read with it, which stamps the texcoord records of this buffer.
		std::uint64_t textureFlips = 0;

		// LODTexParams.z: 1 when the byte at AE 390936 is set, else 0.
		std::uint8_t lodTexParamsZ = 0;
		// LandscapeTexture5to6IsSnow: .z is 1 when AE 391641 is set, .w is 1 / (float)(int at AE 391662).
		std::uint8_t landSnowZ = 0;
		std::int32_t landSnowDivisor = 0;

		// SnowRimLightParameters (PS 34): AE 391650, AE 391653, AE 391656, with .w 1 when AE 391659 is set.
		std::array<float, 3> snowRim{};
		std::uint8_t snowRimW = 0;
		// CharacterLightParams (PS 35): 16 bytes at AE 391001 while the full-bright byte AE 390964 is set, else zero.
		std::array<float, 4> characterLight{};
		std::uint8_t fullBright = 0;

		// IBLParams (PS 29): x is shader +0xcc, yzw shader +0xd0 if the byte at +0xf0 is set, else +0xe0.
		// False until the lighting shader is known, which fails EvaluateVanilla.
		bool shaderKnown = false;
		std::array<float, 4> ibl{};

		// For t5 when an envmap material has no mask: the default texture at AE 411503.
		ID3D11ShaderResourceView* envMaskDefaultView = nullptr;

		// BSGraphics::State's default NiSourceTextures, which material fields are compared with, and their views.
		const void* defaultBlack = nullptr;
		const void* defaultWhite = nullptr;
		const void* defaultNormalMap = nullptr;
		ID3D11ShaderResourceView* defaultBlackView = nullptr;
		ID3D11ShaderResourceView* defaultWhiteView = nullptr;
		ID3D11ShaderResourceView* defaultNormalMapView = nullptr;

		// t12 and t13 of WorldMap passes, rock and snow normals: BSShaderManager::State +0x70 and +0x78.
		std::array<ID3D11ShaderResourceView*, 2> worldMapOverlayViews{};

		// For t0.
		std::array<ID3D11ShaderResourceView*, kVanillaRenderTargetCapacity> renderTargetViews{};
	};

	VanillaFrame SampleVanillaFrame();

	/** @brief Null outside the array. The engine indexes unchecked. */
	inline ID3D11ShaderResourceView* RenderTargetView(const VanillaFrame& a_frame, std::int32_t a_index)
	{
		return a_index >= 0 && static_cast<std::uint32_t>(a_index) < kVanillaRenderTargetCapacity ? a_frame.renderTargetViews[static_cast<std::size_t>(a_index)] : nullptr;
	}

	/** @brief The descriptor after SetupTechnique's remap (AE 107297): 0x12 -> 9 and 7 -> 0, each unless its byte is set. Idempotent. */
	inline std::uint32_t TechniqueDescriptor(std::uint32_t a_pass, const VanillaFrame& a_frame)
	{
		const std::uint32_t technique = a_pass & 0x3f000000u;
		if (technique == 0x12000000u && !a_frame.techniqueByte12)
			return (a_pass & 0xc9ffffffu) | 0x9000000u;
		if (technique == 0x7000000u && !a_frame.techniqueByte7)
			return a_pass & 0xc0ffffffu;
		return a_pass;
	}
}
