#pragma once

// The constant records DCLF evaluates in place of the engine's setup functions: ConstantBlock and the Lighting layouts,
// MaterialRecord for SetupMaterial, TechniqueConstants for SetupTechnique and GeometryConstants for SetupGeometry.

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>

#include "SceneRenderer/Extensions/MaterialPorts.h"
#include "SceneRenderer/Extensions/Materials.h"
#include "SceneRenderer/Shading/FrameGlobals.h"

struct ID3D11ShaderResourceView;

namespace SceneRenderer
{
	/** @brief Lighting shader constant variable counts. */
	inline constexpr std::uint32_t kLightingVSVariables = 17;
	inline constexpr std::uint32_t kLightingPSVariables = 51;
	// The engine's variables in the order of their indices, by the names Lighting.hlsl gives them.
	inline constexpr std::string_view kLightingVSNames[] = { "World", "PreviousWorld", "EyePosition", "LandBlendParams", "TreeParams", "WindTimers", "TextureProj",
		"IndexScale", "WorldMapOverlayParameters", "LeftEyeCenter", "RightEyeCenter", "TexcoordOffset", "HighDetailRange", "FogParam", "FogNearColor", "FogFarColor",
		"Bones" };
	inline constexpr std::string_view kLightingPSNames[] = { "NumLightNumShadowLight", "PointLightPosition", "PointLightColor", "DirLightDirection", "DirLightColor",
		"DirectionalAmbient", "AmbientSpecularTintAndFresnelPower", "MaterialData", "EmitColor", "AlphaTestRef", "ShadowLightMaskSelect", "VPOSOffset",
		"ProjectedUVParams", "ProjectedUVParams2", "ProjectedUVParams3", "SplitDistance", "SSRParams", "WorldMapOverlayParametersPS", "AmbientColor", "FogColor",
		"ColourOutputClamp", "EnvmapData", "ParallaxOccData", "TintColor", "LODTexParams", "SpecularColor", "SparkleParams", "MultiLayerParallaxData",
		"LightingEffectParams", "IBLParams", "LandscapeTexture1to4IsSnow", "LandscapeTexture5to6IsSnow", "LandscapeTexture1to4IsSpecPower",
		"LandscapeTexture5to6IsSpecPower", "SnowRimLightParameters", "CharacterLightParams", "PBRFlags", "PBRParams1", "LandscapeTexture2PBRParams",
		"LandscapeTexture3PBRParams", "LandscapeTexture4PBRParams", "LandscapeTexture5PBRParams", "LandscapeTexture6PBRParams", "PBRParams2",
		"LandscapeTexture1GlintParameters", "LandscapeTexture2GlintParameters", "LandscapeTexture3GlintParameters", "LandscapeTexture4GlintParameters",
		"LandscapeTexture5GlintParameters", "LandscapeTexture6GlintParameters", "MaterialObjectRGBScale" };
	static_assert(std::size(kLightingVSNames) == kLightingVSVariables && std::size(kLightingPSNames) == kLightingPSVariables);

	/** @brief The index of a Lighting vertex variable. An unknown name does not compile. */
	consteval std::uint32_t VSVariable(std::string_view a_name)
	{
		for (std::uint32_t i = 0; i < kLightingVSVariables; ++i)
			if (kLightingVSNames[i] == a_name)
				return i;
		throw "no Lighting vertex variable has this name";
	}
	/** @brief The index of a Lighting pixel variable. An unknown name does not compile. */
	consteval std::uint32_t PSVariable(std::string_view a_name)
	{
		for (std::uint32_t i = 0; i < kLightingPSVariables; ++i)
			if (kLightingPSNames[i] == a_name)
				return i;
		throw "no Lighting pixel variable has this name";
	}
	inline constexpr std::uint32_t kPixelTextureSlots = 16;
	// The sampler every Lighting material row has for the terrain virtual texture. No Lighting material samples with it.
	inline constexpr std::uint32_t kTerrainVTSamplerSlot = 7;

	// A material contributor's own textures go to MaterialRecord::featureTextures, by the slot Core assigned them.
	static_assert(Extensions::kFeatureTextureSlots <= 32);  // one bit each in the build's row state

	/** @brief Bits for components the engine did not write. A quiet NaN no engine code produces. A signaling NaN would be quietened by float copies. */
	inline constexpr std::uint32_t kUnwrittenBits = 0x7fdadbadu;

	/** @brief Filter mode for a sampler slot nothing set, so the draw inherits the previous draw's. */
	inline constexpr std::uint32_t kUnwrittenFilterMode = 0xffffffffu;

	/** @brief Floats in a constant block: every offset a constant-table byte can express, plus a float4. */
	inline constexpr std::uint32_t kConstantBlockFloats = 256 + 4;

	/** @brief Where each Lighting variable lives in a ConstantBlock. The per-geometry point light arrays share the scratch region. */
	const StageLayout& LightingVSLayout();
	const StageLayout& LightingPSLayout();

	/** @brief One constant group's values in StageLayout order. Unwritten components hold kUnwrittenBits. */
	struct ConstantBlock
	{
		alignas(16) std::array<float, kConstantBlockFloats> floats;

		void Reset();
		bool Written(std::uint32_t a_float) const { return std::bit_cast<std::uint32_t>(floats[a_float]) != kUnwrittenBits; }
		/** @brief Bit equality, because kUnwrittenBits is a NaN and never compares equal as a float. */
		bool SameBits(const ConstantBlock& a_other) const { return std::memcmp(floats.data(), a_other.floats.data(), sizeof(floats)) == 0; }
		bool SameBits(const ConstantBlock& a_other, std::uint32_t a_float) const
		{
			return std::bit_cast<std::uint32_t>(floats[a_float]) == std::bit_cast<std::uint32_t>(a_other.floats[a_float]);
		}
	};

	/** @brief What BSLightingShader::SetupMaterial binds for one (material, pass descriptor) pair. */
	struct MaterialRecord
	{
		ConstantBlock vs;
		ConstantBlock ps;
		std::array<ID3D11ShaderResourceView*, kPixelTextureSlots> textures{};
		std::array<std::uint32_t, kPixelTextureSlots> addressModes{};
		std::array<std::uint32_t, kPixelTextureSlots> filterModes{};  // kUnwrittenFilterMode where SetupMaterial leaves it
		std::uint32_t textureWritten = 0;
		// The contributors' registers by slot. Null where the feature binds nothing, so the draw takes the frame's.
		std::array<ID3D11ShaderResourceView*, Extensions::kFeatureTextureSlots> featureTextures{};
		// The contributors' own bits, which the shaders read from the material row (MaterialRowHeader::featureFlags).
		std::uint32_t featureFlags = 0;
		// The texture slot, plus 1, whose texture is the draw's height map, and the channel of the height. The material's row then
		// names its bounds (MaterialRowHeader::heightBounds). 0 for a material without parallax.
		std::uint8_t heightSlot = 0;
		std::uint8_t heightChannel = 0;
		// Which shader's SetupMaterial made it, which sets the variable space of vs and ps.
		std::uint8_t kind = kMaterialKindLighting;

		/** @brief Member-wise equality. Not memcmp, because the 16-byte alignment leaves 12 bytes of padding that are never written. */
		bool operator==(const MaterialRecord& a_other) const
		{
			return vs.SameBits(a_other.vs) && ps.SameBits(a_other.ps) &&
			       textures == a_other.textures && addressModes == a_other.addressModes &&
			       filterModes == a_other.filterModes && textureWritten == a_other.textureWritten && featureTextures == a_other.featureTextures &&
			       featureFlags == a_other.featureFlags && heightSlot == a_other.heightSlot &&
			       heightChannel == a_other.heightChannel && kind == a_other.kind;
		}
	};

	/** @brief What BSLightingShader::SetupTechnique writes for one pass descriptor: fog, colour output clamp and sampler filter modes. */
	struct TechniqueConstants
	{
		ConstantBlock vs;
		ConstantBlock ps;
		std::array<std::uint32_t, kPixelTextureSlots> filterModes{};  // kUnwrittenFilterMode where SetupTechnique leaves it
		bool shadowMask = false;                                      // binds the shadow mask to t14 and sets VPOSOffset
		ID3D11ShaderResourceView* shadowMaskTexture = nullptr;
	};

	inline constexpr std::uint32_t kShadowMaskSlot = 14;

	/** @brief Game thread, in the game half. What SetupTechnique reads of the engine now. */
	TechniqueInputs SampleTechniqueInputs();
	/** @brief The fog SetupTechnique reads (AE 107320): a_sceneNode's fog property, none without one. */
	void SampleFog(const RE::ShadowSceneNode* a_sceneNode, TechniqueInputs& a_inputs);
	/** @brief Pure. SetupTechnique's writes for a pass descriptor from sampled inputs. */
	void EvaluateTechnique(std::uint32_t a_passDescriptor, const TechniqueInputs& a_inputs, TechniqueConstants& a_out);
	/** @brief EvaluateTechnique from the frame's sample. */
	inline void EvaluateTechnique(std::uint32_t a_passDescriptor, TechniqueConstants& a_out)
	{
		EvaluateTechnique(a_passDescriptor, FrameGlobals::Current().technique, a_out);
	}

	/** @brief What EvaluateTechnique reads of a pass descriptor. Descriptors with the same key evaluate the same within a frame. */
	inline std::uint32_t TechniqueKey(std::uint32_t a_passDescriptor)
	{
		const bool shadowLights = (a_passDescriptor & (1u << 13)) || (a_passDescriptor & 0x1c0u);
		const bool shadowMask = shadowLights && (a_passDescriptor & (1u << 14));
		return (((a_passDescriptor >> 24) & 0x3f) << 1) | (shadowMask ? 1u : 0u);
	}

	struct GeometryConstants
	{
		ConstantBlock vs;
		ConstantBlock ps;
	};
}
