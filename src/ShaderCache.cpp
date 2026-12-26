#include "ShaderCache.h"
#include "Globals.h"
#include "ShaderTools/LegacyGraphicsCompatibility.h"
#include "Util.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <DevBenchAPI.h>
#endif

#include <d3dcommon.h>

#include "State.h"
#include "Utils/D3D.h"
#include "Utils/FileRename.h"
#include "Utils/Logging.h"
#include "Utils/SharedShaderStore.h"

#include <ORGModuleServices/ShaderStore.h>

#include "Features/DrawcallLimitFix.h"
#include "Features/DynamicCubemaps.h"
#include "Features/ExtendedMaterials.h"
#include "Features/InteriorSun.h"
#include "Features/TreeWind.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include "Plugin.h"

namespace SIE
{
	// Capacity of the preprocessor-define arrays handed to the per-type GetXShaderDefines writers, none of which
	// bounds-check. A Lighting permutation with many features loaded fills a large share of the array.
	constexpr size_t kMaxShaderDefines = 128;

	namespace SShaderCache
	{
		static std::string GetShaderString(ShaderClass, const RE::BSShader&, uint32_t, bool = false);
		/**
		@brief Get the BSShader::Type from the ShaderString
		@param a_key The key generated from GetShaderString
		@return A string with a valid BSShader::Type
		*/
		static std::string GetTypeFromShaderString(const std::string&);

		static std::wstring GetShaderPath(const std::string_view& name)
		{
			return std::format(L"Data/Shaders/{}.hlsl", std::wstring(name.begin(), name.end()));
		}

		/**
		 * @brief Whether an image-space shader is BSLensFlare, the lens flare sprite.
		 *
		 * Tells it by name (+0x120, set by every image-space constructor; SE and AE). Its constructor never sets
		 * originalShaderName (+0x128), so that field holds whatever the allocation held: never read it for this shader.
		 */
		static bool IsLensFlareSprite(const RE::BSImagespaceShader& a_shader)
		{
			return a_shader.name != nullptr && std::string_view(a_shader.name) == "BSLensFlare";
		}

		/**
		 * @brief The source file (under Data/Shaders, without .hlsl) an image-space shader builds from.
		 *
		 * This is the engine's originalShaderName, except for two engine quirks: BSLensFlare has none (the field is left
		 * uninitialized), and the three lighting composites carry the misspelling "ISLigthingComposite".
		 */
		static const char* GetImagespaceSourceName(const RE::BSImagespaceShader& a_shader)
		{
			if (IsLensFlareSprite(a_shader))
				return "ISLensFlare";
			if (a_shader.originalShaderName == nullptr)
				return "ImageSpace";
			if (std::string_view(a_shader.originalShaderName) == "ISLigthingComposite")
				return "ISLightingComposite";
			return a_shader.originalShaderName;
		}

		/** @brief The source file a shader builds from: GetImagespaceSourceName for image-space shaders, else the fxp name. */
		static const char* GetSourceName(const RE::BSShader& a_shader)
		{
			return a_shader.shaderType == RE::BSShader::Type::ImageSpace ?
			           GetImagespaceSourceName(static_cast<const RE::BSImagespaceShader&>(a_shader)) :
			           a_shader.fxpFilename;
		}

		static void GetLightingShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			static REL::Relocation<void(uint32_t, D3D_SHADER_MACRO*)> VanillaGetLightingShaderDefines(RELOCATION_ID(101631, 108698));
			constexpr auto pbrMato = static_cast<uint32_t>(ShaderCache::LightingShaderFlags::PbrMato);
			VanillaGetLightingShaderDefines(descriptor & ~pbrMato, defines.data());

			size_t lastIndex = std::ranges::find_if(defines, [](const D3D_SHADER_MACRO& macro) { return macro.Name == nullptr; }) - defines.begin();

			if (descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::Deferred)) {
				defines[lastIndex++] = { "DEFERRED", nullptr };
			}
			if ((descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::TruePbr)) != 0) {
				defines[lastIndex++] = { "TRUE_PBR", nullptr };
				if ((descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::AnisoLighting)) != 0) {
					defines[lastIndex++] = { "GLINT", nullptr };
				}
			} else if ((descriptor & pbrMato) && (descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::ProjectedUV))) {
				defines[lastIndex++] = { "PBR_MATO", nullptr };
				defines[lastIndex++] = { "GLINT", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Lighting)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetBloodSplaterShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			size_t lastIndex = 0;
			if (descriptor == static_cast<uint32_t>(ShaderCache::BloodSplatterShaderTechniques::Splatter)) {
				defines[lastIndex++] = { "SPLATTER", nullptr };
			} else if (descriptor == static_cast<uint32_t>(ShaderCache::BloodSplatterShaderTechniques::Flare)) {
				defines[lastIndex++] = { "FLARE", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::BloodSplatter)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetDistantTreeShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			const auto technique = descriptor & 1;
			size_t lastIndex = 0;
			if (technique == static_cast<uint32_t>(ShaderCache::DistantTreeShaderTechniques::Depth)) {
				defines[lastIndex++] = { "RENDER_DEPTH", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::DistantTreeShaderFlags::AlphaTest)) {
				defines[lastIndex++] = { "DO_ALPHA_TEST", nullptr };
			}

			if (descriptor & static_cast<uint32_t>(ShaderCache::DistantTreeShaderFlags::Deferred)) {
				defines[lastIndex++] = { "DEFERRED", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::DistantTree)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetSkyShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			using enum ShaderCache::SkyShaderTechniques;

			const auto technique = static_cast<ShaderCache::SkyShaderTechniques>(descriptor & 255);
			size_t lastIndex = 0;
			switch (technique) {
			case SunOcclude:
				{
					defines[lastIndex++] = { "OCCLUSION", nullptr };
					break;
				}
			case SunGlare:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					defines[lastIndex++] = { "DITHER", nullptr };
					break;
				}
			case MoonAndStarsMask:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					defines[lastIndex++] = { "MOONMASK", nullptr };
					break;
				}
			case Stars:
				{
					defines[lastIndex++] = { "HORIZFADE", nullptr };
					break;
				}
			case Clouds:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					defines[lastIndex++] = { "CLOUDS", nullptr };
					break;
				}
			case CloudsLerp:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					defines[lastIndex++] = { "CLOUDS", nullptr };
					defines[lastIndex++] = { "TEXLERP", nullptr };
					break;
				}
			case CloudsFade:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					defines[lastIndex++] = { "CLOUDS", nullptr };
					defines[lastIndex++] = { "TEXFADE", nullptr };
					break;
				}
			case Texture:
				{
					defines[lastIndex++] = { "TEX", nullptr };
					break;
				}
			case Sky:
				{
					defines[lastIndex++] = { "DITHER", nullptr };
					break;
				}
			}

			uint32_t flags = descriptor >> 8;

			if (flags) {
				defines[lastIndex++] = { "DEFERRED", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Sky)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetGrassShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			const auto technique = descriptor & 0b1111;
			size_t lastIndex = 0;
			if (technique == static_cast<uint32_t>(ShaderCache::GrassShaderTechniques::RenderDepthStencil) ||
				technique == static_cast<uint32_t>(ShaderCache::GrassShaderTechniques::RenderDepth)) {
				defines[lastIndex++] = { "RENDER_DEPTH", nullptr };
			} else if (technique == static_cast<uint32_t>(ShaderCache::GrassShaderTechniques::TruePbr)) {
				defines[lastIndex++] = { "TRUE_PBR", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::GrassShaderFlags::AlphaTest)) {
				defines[lastIndex++] = { "DO_ALPHA_TEST", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::GrassShaderFlags::SimpleShading)) {
				defines[lastIndex++] = { "GRASS_SIMPLE_SHADING", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::GrassShaderFlags::PbrNoFuzz)) {
				defines[lastIndex++] = { "GRASS_PBR_NO_FUZZ", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::GrassShaderFlags::PbrNoDisplacement)) {
				defines[lastIndex++] = { "GRASS_PBR_NO_DISPLACEMENT", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Grass)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetParticleShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			using enum ShaderCache::ParticleShaderTechniques;

			const auto technique = static_cast<ShaderCache::ParticleShaderTechniques>(descriptor);
			size_t lastIndex = 0;
			switch (technique) {
			case ParticlesGryColor:
				{
					defines[lastIndex++] = { "GRAYSCALE_TO_COLOR", nullptr };
					break;
				}
			case ParticlesGryAlpha:
				{
					defines[lastIndex++] = { "GRAYSCALE_TO_ALPHA", nullptr };
					break;
				}
			case ParticlesGryColorAlpha:
				{
					defines[lastIndex++] = { "GRAYSCALE_TO_COLOR", nullptr };
					defines[lastIndex++] = { "GRAYSCALE_TO_ALPHA", nullptr };
					break;
				}
			case EnvCubeSnow:
				{
					defines[lastIndex++] = { "ENVCUBE", nullptr };
					defines[lastIndex++] = { "SNOW", nullptr };
					break;
				}
			case EnvCubeRain:
				{
					defines[lastIndex++] = { "ENVCUBE", nullptr };
					defines[lastIndex++] = { "RAIN", nullptr };
					break;
				}
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Particle)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetEffectShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			size_t lastIndex = 0;

			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Vc)) {
				defines[lastIndex++] = { "VC", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::TexCoord)) {
				defines[lastIndex++] = { "TEXCOORD", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::TexCoordIndex)) {
				defines[lastIndex++] = { "TEXCOORD_INDEX", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Skinned)) {
				defines[lastIndex++] = { "SKINNED", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Normals)) {
				defines[lastIndex++] = { "NORMALS", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::BinormalTangent)) {
				defines[lastIndex++] = { "BINORMAL_TANGENT", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Texture)) {
				defines[lastIndex++] = { "TEXTURE", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::IndexedTexture)) {
				defines[lastIndex++] = { "INDEXED_TEXTURE", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Falloff)) {
				defines[lastIndex++] = { "FALLOFF", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::AddBlend)) {
				defines[lastIndex++] = { "ADDBLEND", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::MultBlend)) {
				defines[lastIndex++] = { "MULTBLEND", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Particles)) {
				defines[lastIndex++] = { "PARTICLES", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::StripParticles)) {
				defines[lastIndex++] = { "STRIP_PARTICLES", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Blood)) {
				defines[lastIndex++] = { "BLOOD", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Membrane)) {
				defines[lastIndex++] = { "MEMBRANE", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Lighting)) {
				defines[lastIndex++] = { "LIGHTING", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::ProjectedUv)) {
				defines[lastIndex++] = { "PROJECTED_UV", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Soft)) {
				defines[lastIndex++] = { "SOFT", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::GrayscaleToColor)) {
				defines[lastIndex++] = { "GRAYSCALE_TO_COLOR", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::GrayscaleToAlpha)) {
				defines[lastIndex++] = { "GRAYSCALE_TO_ALPHA", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::IgnoreTexAlpha)) {
				defines[lastIndex++] = { "IGNORE_TEX_ALPHA", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::MultBlendDecal)) {
				defines[lastIndex++] = { "MULTBLEND_DECAL", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::AlphaTest)) {
				defines[lastIndex++] = { "ALPHA_TEST", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::SkyObject)) {
				defines[lastIndex++] = { "SKY_OBJECT", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::MsnSpuSkinned)) {
				defines[lastIndex++] = { "MSN_SPU_SKINNED", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::MotionVectorsNormals)) {
				defines[lastIndex++] = { "MOTIONVECTORS_NORMALS", nullptr };
			}

			if (descriptor & static_cast<uint32_t>(ShaderCache::EffectShaderFlags::Deferred)) {
				defines[lastIndex++] = { "DEFERRED", nullptr };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Effect)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetWaterShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			size_t lastIndex = 0;
			defines[lastIndex++] = { "WATER", nullptr };
			defines[lastIndex++] = { "FOG", nullptr };

			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Vc)) {
				defines[lastIndex++] = { "VC", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::NormalTexCoord)) {
				defines[lastIndex++] = { "NORMAL_TEXCOORD", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Reflections)) {
				defines[lastIndex++] = { "REFLECTIONS", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Refractions)) {
				defines[lastIndex++] = { "REFRACTIONS", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Depth)) {
				defines[lastIndex++] = { "DEPTH", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Interior)) {
				defines[lastIndex++] = { "INTERIOR", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Wading)) {
				defines[lastIndex++] = { "WADING", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::VertexAlphaDepth)) {
				defines[lastIndex++] = { "VERTEX_ALPHA_DEPTH", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Cubemap)) {
				defines[lastIndex++] = { "CUBEMAP", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::Flowmap)) {
				defines[lastIndex++] = { "FLOWMAP", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(ShaderCache::WaterShaderFlags::BlendNormals)) {
				defines[lastIndex++] = { "BLEND_NORMALS", nullptr };
			}

			const auto technique = (descriptor >> 11) & 0xF;
			if (technique == static_cast<uint32_t>(ShaderCache::WaterShaderTechniques::Underwater)) {
				defines[lastIndex++] = { "UNDERWATER", nullptr };
			} else if (technique == static_cast<uint32_t>(ShaderCache::WaterShaderTechniques::Lod)) {
				defines[lastIndex++] = { "LOD", nullptr };
			} else if (technique == static_cast<uint32_t>(ShaderCache::WaterShaderTechniques::Stencil)) {
				defines[lastIndex++] = { "STENCIL", nullptr };
			} else if (technique == static_cast<uint32_t>(ShaderCache::WaterShaderTechniques::Simple)) {
				defines[lastIndex++] = { "SIMPLE", nullptr };
			} else if (technique < 8) {
				static constexpr std::array<const char*, 8> numLightDefines = { { "0", "1", "2", "3", "4",
					"5", "6", "7" } };
				defines[lastIndex++] = { "SPECULAR", nullptr };
				defines[lastIndex++] = { "NUM_SPECULAR_LIGHTS", numLightDefines[technique] };
			}

			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::Water)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}

			defines[lastIndex] = { nullptr, nullptr };
		}

		static void GetUtilityShaderDefines(uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			using enum ShaderCache::UtilityShaderFlags;

			// Before 1.7.99 the engine writes a 3-bit shadow-filter field, and its constant 3 is the PCF filter (selector 4 here).
			// The shader hooks already rewrite it; this covers any caller that passes the engine's descriptor as it is.
			if (LegacyGraphicsCompatibility::IsLegacyVersion())
				descriptor = LegacyGraphicsCompatibility::NormalizeLegacyUtilityDescriptor(descriptor);

			size_t lastIndex = 0;
			const auto shadowMaskFlags = static_cast<uint32_t>(RenderShadowmask) |
			                             static_cast<uint32_t>(RenderShadowmaskDpb) |
			                             static_cast<uint32_t>(RenderShadowmaskPb) |
			                             static_cast<uint32_t>(RenderShadowmaskSpot);
			const bool hasShadowMask = (descriptor & shadowMaskFlags) != 0;

			if (descriptor & static_cast<uint32_t>(Vc)) {
				defines[lastIndex++] = { "VC", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(Texture)) {
				defines[lastIndex++] = { "TEXTURE", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(Skinned)) {
				defines[lastIndex++] = { "SKINNED", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(Normals)) {
				defines[lastIndex++] = { "NORMALS", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(AlphaTest)) {
				defines[lastIndex++] = { "ALPHA_TEST", nullptr };
			}

			if (descriptor & static_cast<uint32_t>(LodLandscape)) {
				if (descriptor &
					(static_cast<uint32_t>(RenderShadowmask) |
						static_cast<uint32_t>(RenderShadowmaskSpot))) {
					defines[lastIndex++] = { "FOCUS_SHADOW", nullptr };
				} else {
					defines[lastIndex++] = { "LOD_LANDSCAPE", nullptr };
				}
			}

			if ((descriptor & static_cast<uint32_t>(RenderNormal)) &&
				!(descriptor & static_cast<uint32_t>(RenderNormalClear))) {
				defines[lastIndex++] = { "RENDER_NORMAL", nullptr };

			} else if (!(descriptor & static_cast<uint32_t>(RenderNormal)) &&
					   (descriptor & static_cast<uint32_t>(RenderNormalClear))) {
				defines[lastIndex++] = { "RENDER_NORMAL_CLEAR", nullptr };

			} else if ((descriptor & static_cast<uint32_t>(RenderNormal)) &&
					   (descriptor & static_cast<uint32_t>(RenderNormalClear))) {
				defines[lastIndex++] = { "STENCIL_ABOVE_WATER", nullptr };
			}

			if (descriptor & static_cast<uint32_t>(RenderNormalFalloff)) {
				defines[lastIndex++] = { "RENDER_NORMAL_FALLOFF", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderNormalClamp)) {
				defines[lastIndex++] = { "RENDER_NORMAL_CLAMP", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderDepth)) {
				defines[lastIndex++] = { "RENDER_DEPTH", nullptr };
			}

			if (descriptor & static_cast<uint32_t>(OpaqueEffect)) {
				defines[lastIndex++] = { "OPAQUE_EFFECT", nullptr };

				if (!(descriptor & static_cast<uint32_t>(RenderShadowmap)) &&
					(descriptor & static_cast<uint32_t>(AdditionalAlphaMask))) {
					defines[lastIndex++] = { "ADDITIONAL_ALPHA_MASK", nullptr };
				}
				if (descriptor & static_cast<uint32_t>(GrayscaleToAlpha)) {
					defines[lastIndex++] = { "GRAYSCALE_TO_ALPHA", nullptr };
				}
			} else {
				if (descriptor & static_cast<uint32_t>(RenderShadowmap)) {
					defines[lastIndex++] = { "RENDER_SHADOWMAP", nullptr };

					if (descriptor & static_cast<uint32_t>(RenderShadowmapPb)) {
						defines[lastIndex++] = { "RENDER_SHADOWMAP_PB", nullptr };
					}
				} else if (descriptor &
						   static_cast<uint32_t>(AdditionalAlphaMask)) {
					defines[lastIndex++] = { "ADDITIONAL_ALPHA_MASK", nullptr };
				}
				if (descriptor & static_cast<uint32_t>(RenderShadowmapClamped)) {
					defines[lastIndex++] = { "RENDER_SHADOWMAP_CLAMPED", nullptr };
				}
			}

			if ((descriptor & static_cast<uint32_t>(GrayscaleMask)) &&
				!hasShadowMask) {
				defines[lastIndex++] = { "GRAYSCALE_MASK", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderShadowmask)) {
				defines[lastIndex++] = { "RENDER_SHADOWMASK", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderShadowmaskSpot)) {
				defines[lastIndex++] = { "RENDER_SHADOWMASKSPOT", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderShadowmaskPb)) {
				defines[lastIndex++] = { "RENDER_SHADOWMASKPB", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderShadowmaskDpb)) {
				defines[lastIndex++] = { "RENDER_SHADOWMASKDPB", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(RenderBaseTexture)) {
				defines[lastIndex++] = { "RENDER_BASE_TEXTURE", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(TreeAnim)) {
				defines[lastIndex++] = { "TREE_ANIM", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(LodObject)) {
				defines[lastIndex++] = { "LOD_OBJECT", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(LocalMapFogOfWar)) {
				defines[lastIndex++] = { "LOCALMAP_FOGOFWAR", nullptr };
			}
			if (descriptor & static_cast<uint32_t>(TruePbr)) {
				defines[lastIndex++] = { "TRUE_PBR", nullptr };
			}

			if (hasShadowMask) {
				auto shaderFilter = (descriptor >> 17) & 0xFu;
				switch (shaderFilter) {
				case 0:
				case 1:
				case 2:
				case 4:
				case 8:
					break;
				default:
					logger::error("Unsupported Utility shadow-filter selector {:#x} in descriptor {:#010x}", shaderFilter, descriptor);
					shaderFilter = 0;
					break;
				}

				static constexpr std::array<const char*, 9> shadowFilters = {
					{ "0", "1", "2", nullptr, "4", nullptr, nullptr, nullptr, "8" }
				};
				defines[lastIndex++] = { "SHADOWFILTER", shadowFilters[shaderFilter] };
			} else if ((!(descriptor & static_cast<uint32_t>(OpaqueEffect)) &&
						   (descriptor &
							   static_cast<uint32_t>(RenderShadowmap))) ||
					   (descriptor & static_cast<uint32_t>(RenderDepth))) {
				if (descriptor & static_cast<uint32_t>(DepthWriteDecals)) {
					defines[lastIndex++] = { "DEPTH_WRITE_DECALS", nullptr };
				}
			} else {
				if (descriptor & (static_cast<uint32_t>(DepthWriteDecals) |
									 static_cast<uint32_t>(DebugColor))) {
					defines[lastIndex++] = { "DEBUG_COLOR", nullptr };
				}
				if (descriptor & static_cast<uint32_t>(DebugShadowSplit)) {
					defines[lastIndex++] = { "DEBUG_SHADOWSPLIT", nullptr };
				}
			}

			defines[lastIndex++] = { "SHADOWSPLITCOUNT", "3" };

			if ((descriptor & 0x14000) != 0x14000 &&
				((descriptor & 0x20004000) == 0x4000 || (descriptor & 0x1E02000) == 0x2000) &&
				!(descriptor & 0x80) && (descriptor & 0x14000) != 0x10000) {
				defines[lastIndex++] = { "NO_PIXEL_SHADER", nullptr };
			}

			// Utility does not take the general feature defines (features that define for every shader type would
			// change Utility permutations); Tree Wind needs its define here so depth and shadows sway with Lighting.
			if (globals::features::treeWind.loaded && globals::features::treeWind.HasShaderDefine(RE::BSShader::Type::Utility)) {
				defines[lastIndex++] = { globals::features::treeWind.GetShaderDefineName().data(), nullptr };
			}
			// LOD land's depth pass snaps to the LAND heights as its Lighting pass does.
			if ((descriptor & static_cast<uint32_t>(LodLandscape)) && globals::features::extendedMaterials.loaded && globals::features::extendedMaterials.TerrainVTActive()) {
				defines[lastIndex++] = { "EM_TERRAIN_VT", nullptr };
			}
			// The sun's mask and its casters read the window entry maps.
			if (globals::features::interiorSun.loaded && InteriorSunWindows::Wanted()) {
				defines[lastIndex++] = { "INTERIOR_SUN_WINDOWS", nullptr };
			}

			defines[lastIndex++] = { nullptr, nullptr };
		}

		static void GetImagespaceShaderDefines(const RE::BSShader& shader, std::span<D3D_SHADER_MACRO> defines)
		{
			auto& isShader = const_cast<RE::BSImagespaceShader&>(static_cast<const RE::BSImagespaceShader&>(shader));
			auto* macros = reinterpret_cast<RE::BSImagespaceShader::ShaderMacro*>(defines.data());
			isShader.GetShaderMacros(macros);
			size_t lastIndex = std::ranges::find_if(defines, [](const D3D_SHADER_MACRO& macro) { return macro.Name == nullptr; }) - defines.begin();
			for (auto* feature : Feature::GetFeatureList()) {
				if (feature->loaded && feature->HasShaderDefine(RE::BSShader::Type::ImageSpace)) {
					defines[lastIndex++] = { feature->GetShaderDefineName().data(), nullptr };
					auto options = feature->GetShaderDefineOptions();
					if (!options.empty()) {
						for (auto& option : options) {
							const char* definition = option.second.empty() ? nullptr : option.second.data();
							defines[lastIndex++] = { option.first.data(), definition };
						}
					}
				}
			}
			defines[lastIndex] = { nullptr, nullptr };
			return;
		}

		/** @brief A permutation's defines from its shader type alone. ImageSpace's come from the shader object, so it gets none here. */
		static void GetShaderDefines(RE::BSShader::Type type, uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			switch (type) {
			case RE::BSShader::Type::Grass:
				GetGrassShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Sky:
				GetSkyShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Water:
				GetWaterShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::BloodSplatter:
				GetBloodSplaterShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Lighting:
				GetLightingShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::DistantTree:
				GetDistantTreeShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Particle:
				GetParticleShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Effect:
				GetEffectShaderDefines(descriptor, defines);
				break;
			case RE::BSShader::Type::Utility:
				GetUtilityShaderDefines(descriptor, defines);
				break;
			default:
				break;
			}
		}

		static void GetShaderDefines(const RE::BSShader& shader, uint32_t descriptor, std::span<D3D_SHADER_MACRO> defines)
		{
			if (shader.shaderType.get() == RE::BSShader::Type::ImageSpace)
				GetImagespaceShaderDefines(shader, defines);
			else
				GetShaderDefines(shader.shaderType.get(), descriptor, defines);
		}

		static std::string MergeDefinesString(std::array<D3D_SHADER_MACRO, kMaxShaderDefines>& defines, bool a_sort = false)
		{
			std::string result;
			if (a_sort)
				std::sort(std::begin(defines), std::end(defines), [](const D3D_SHADER_MACRO& a, const D3D_SHADER_MACRO& b) {
					return std::pair{ std::string_view(a.Name ? a.Name : ""), std::string_view(a.Definition ? a.Definition : "") } <
					       std::pair{ std::string_view(b.Name ? b.Name : ""), std::string_view(b.Definition ? b.Definition : "") };
				});
			for (const auto& def : defines) {
				if (def.Name != nullptr) {
					result += def.Name;
					if (def.Definition != nullptr && !std::string_view(def.Definition).empty()) {
						result += "=";
						result += def.Definition;
					}
					result += ' ';
				} else {
					if (a_sort)
						continue;
					break;
				}
			}
			return result;
		}

		/** @brief The name a shader's keys start with. */
		static const char* KeySourceName(const RE::BSShader& shader)
		{
			// BSLensFlare's fxp name is "LensFlare", which says nothing of its source and does not start with "IS" as
			// GetTypeFromShaderString expects, so its key uses its source file name. A null fxp name falls back the same way.
			const bool lensFlareSprite = shader.shaderType == RE::BSShader::Type::ImageSpace &&
			                             IsLensFlareSprite(static_cast<const RE::BSImagespaceShader&>(shader));
			return shader.fxpFilename && !lensFlareSprite ? shader.fxpFilename : GetSourceName(shader);
		}

		/** @brief The shader map key for `defines`, the feature defines GetShaderDefines wrote. */
		static std::string MakeShaderKey(ShaderClass shaderClass, const RE::BSShader& shader, std::array<D3D_SHADER_MACRO, kMaxShaderDefines>& defines)
		{
			return fmt::format("{}:{}:{}", KeySourceName(shader), magic_enum::enum_name(shaderClass), MergeDefinesString(defines, true));
		}

		static std::string GetShaderString(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor, bool hashkey)
		{
			const char* sourceShaderFile = KeySourceName(shader);
			std::array<D3D_SHADER_MACRO, kMaxShaderDefines> defines{};
			SIE::SShaderCache::GetShaderDefines(shader, descriptor, std::span{ defines });
			std::string result;
			if (hashkey)  // generate hashkey so don't include descriptor
				result = MakeShaderKey(shaderClass, shader, defines);
			else
				result = fmt::format("{}:{}:{:X}:{}", sourceShaderFile, magic_enum::enum_name(shaderClass), descriptor, SIE::SShaderCache::MergeDefinesString(defines, true));
			return result;
		}

		std::string GetTypeFromShaderString(const std::string& a_key)
		{
			std::string type = "";
			std::string::size_type pos = a_key.find(':');
			if (pos != std::string::npos)
				type = a_key.substr(0, pos);
			if (type.starts_with("IS") || type == "ReflectionsRayTracing" || type == "LensFlareVisibility")
				type = "ImageSpace";  // fix type for image space shaders
			return type;
		}
	}

	void ShaderCache::QueueStages(const RE::BSShader& a_shader, ShaderClass a_class, uint32_t a_descriptor)
	{
		if (DrawcallLimitFix::HasShaderStages(a_shader))
			compilationSet.Add({ a_class, a_shader, a_descriptor });
	}

	ShaderCache::~ShaderCache()
	{
		Clear();
		StopFileWatcher();
		// Static destruction at process exit: the scheduler's threads have ended, so nothing is waited for. Queued jobs never run.
		std::scoped_lock lock{ compilationSet.compilationMutex };
		compilationStopped = true;
		if (compileScope)
			compileScope->Cancel();
	}

	void ShaderCache::Reload(const std::function<void()>& activate)
	{
		if (pendingReload)
			return;
		pendingReload = activate;
		{
			// Queued compile jobs are dropped and running ones finish without completing their task.
			std::scoped_lock lock{ compilationSet.compilationMutex };
			compilationStopped = true;
			if (compileScope)
				compileScope->Cancel();
		}
		FinishReload();
	}

	void ShaderCache::ServiceFrameEnd()
	{
		if (clearRequested.exchange(false, std::memory_order_acq_rel))
			Clear();
		if (pendingReload)
			FinishReload();
	}

	void ShaderCache::FinishReload()
	{
		{
			// A running job reads what the reload changes, and stores what it built when it ends.
			std::scoped_lock lock{ compilationSet.compilationMutex };
			if (compilationSet.dispatchedTasksInFlight.load(std::memory_order_relaxed) != 0)
				return;
			compileScope = {};
		}
		std::exchange(pendingReload, {})();
		// Before the clear, whose rebuilds of the graph's programs compile with them.
		globals::state->PublishCommonDefines();
		Clear();
		{
			std::scoped_lock lock{ compilationSet.compilationMutex };
			compilationStopped = false;
		}
		DispatchCompilations();
	}

	void ShaderCache::Clear()
	{
		// A clear asks for shaders to be built from what is on disk now, so the store must read the files again.
		Util::BeginShaderStoreGeneration();
		{
			std::unique_lock lockM{ mapMutex };
			shaderMap.clear();
			++shaderMapChanges;
		}
		{
			std::unique_lock lockH{ hlslMapMutex };
			hlslToShaderMap.clear();
		}
		compilationSet.Clear();
		for (auto* feature : Feature::GetFeatureList()) {
			if (feature->loaded) {
				feature->ClearShaderCache();
			}
		}
	}

	bool ShaderCache::Clear(const std::string& a_path)
	{
		std::string lowerFilePath = Util::FixFilePath(a_path);

		// Step 1: Lock hlslMapMutex to find and take the relevant keys
		std::set<std::string> keys;
		{
			std::unique_lock lockH{ hlslMapMutex };
			auto it = hlslToShaderMap.find(lowerFilePath);

			if (it == hlslToShaderMap.end()) {
				return false;
			}

			keys = std::move(it->second);
			hlslToShaderMap.erase(it);
		}

		// Step 2: Drop them from shaderMap without holding hlslMapMutex
		{
			std::unique_lock lockM{ mapMutex };
			for (const auto& key : keys) {
				shaderMap.erase(key);
				logger::debug("Marking recompile for shader: {}", key);
			}
			++shaderMapChanges;
		}

		if (!keys.empty()) {
			logger::debug("Marked {} entries for recompile due to change to {}", keys.size(), a_path);
			compilationSet.Clear();
		}

		return true;
	}

	void ShaderCache::Clear(RE::BSShader::Type a_type)
	{
		logger::debug("Clearing cache for {}", magic_enum::enum_name(a_type));
		ClearShaderMap(a_type);
		compilationSet.Clear();
	}

	void ShaderCache::AddBuiltStages(ShaderClass a_class, const RE::BSShader& a_shader, uint32_t a_descriptor, bool a_built, bool a_fromStore)
	{
		RecordShader(SIE::SShaderCache::GetShaderString(a_class, a_shader, a_descriptor, true), a_shader,
			ShaderCacheResult{ a_built ? ShaderCompilationTask::Status::Completed : ShaderCompilationTask::Status::Failed, system_clock::now(), a_fromStore });
	}

	void ShaderCache::RecordShader(const std::string& key, const RE::BSShader& shader, ShaderCacheResult a_result)
	{
		{
			std::unique_lock lockM{ mapMutex };
			shaderMap.insert_or_assign(key, std::move(a_result));
			++shaderMapChanges;
		}
		const std::wstring path = SIE::SShaderCache::GetShaderPath(SIE::SShaderCache::GetSourceName(shader));
		auto pathString = Util::WStringToString(path);
		// Always create or update an hlsl->shader record so failing compiles are
		// trackable and can be invalidated by the file watcher. This allows
		// Clear(path) to find failed shaders and mark them for recompilation.
		std::string lowerFilePath = Util::FixFilePath(pathString);
		{
			std::unique_lock lockH{ hlslMapMutex };
			hlslToShaderMap[lowerFilePath].insert(key);
		}
	}

	bool ShaderCache::IsShaderCompleted(const std::string& a_key)
	{
		std::string type = SIE::SShaderCache::GetTypeFromShaderString(a_key);
		UpdateShaderModifiedTime(type);
		std::scoped_lock lockM{ mapMutex };
		if (!shaderMap.empty() && shaderMap.contains(a_key)) {
			if (ShaderModifiedSince(type, shaderMap.at(a_key).compileTime)) {
				logger::debug("Shader {} compiled {} before changes at {}",
					a_key,
					std::format("{:%H:%M:%S}", shaderMap.at(a_key).compileTime),
					std::format("{:%H:%M:%S}", GetModifiedShaderMapTime(type)));
				return false;
			}
			return shaderMap.at(a_key).status == ShaderCompilationTask::Status::Completed;
		}
		return false;
	}

	bool ShaderCache::IsShaderCompleted(const ShaderCompilationTask& a_task)
	{
		return IsShaderCompleted(a_task.GetString());
	}

	bool ShaderCache::IsShaderLoadedFromDisk(const std::string& a_key)
	{
		std::scoped_lock lockM{ mapMutex };
		auto it = shaderMap.find(a_key);
		if (it != shaderMap.end())
			return it->second.loadedFromDisk;
		return false;
	}

	ShaderCompilationTask::Status ShaderCache::GetShaderStatus(const std::string& a_key)
	{
		std::scoped_lock lockM{ mapMutex };
		if (!shaderMap.empty() && shaderMap.contains(a_key)) {
			return shaderMap.at(a_key).status;
		}
		return ShaderCompilationTask::Status::Pending;
	}

	std::string ShaderCache::GetShaderStatsString(bool a_timeOnly)
	{
		return compilationSet.GetStatsString(a_timeOnly);
	}

	bool ShaderCache::IsCompiling()
	{
		// ORG requests retained before renderer initialization also run in this pool.
		// Keep the initial compilation gate up until those stage futures have completed.
		return (compilationSet.totalTasks && compilationSet.completedTasks + compilationSet.failedTasks < compilationSet.totalTasks) ||
		       compilationSet.dispatchedTasksInFlight.load(std::memory_order_relaxed) != 0;
	}

	void ShaderCache::RunCompileJob(std::function<void()> a_job)
	{
		compilationSet.EnqueueDirect(std::move(a_job));
	}

	void ShaderCache::StopCompilation()
	{
		if (IsCompiling()) {
			logger::info("Stopping {} remaining shader compilation tasks", compilationSet.totalTasks - compilationSet.completedTasks - compilationSet.failedTasks);
		}
		ssource.request_stop();  // signals any legacy stop_token users
		{
			// No more compile jobs start; running ones finish without completing their task.
			std::scoped_lock lock{ compilationSet.compilationMutex };
			compilationStopped = true;
			if (compileScope)
				compileScope->Cancel();
		}
		compilationSet.Clear();
	}

	bool ShaderCache::IsDump() const
	{
		return isDump;
	}

	void ShaderCache::SetDump(bool value)
	{
		isDump = value;
	}

	void ShaderCache::ReloadShaderSources()
	{
		Util::BeginShaderStoreGeneration();
	}

	bool ShaderCache::IsDiskCache() const
	{
		return isDiskCache;
	}

	void ShaderCache::SetDiskCache(bool value)
	{
		isDiskCache = value;
	}

	void ShaderCache::SetBackgroundCompilation(bool value)
	{
		{
			// Serialize with WaitTake's predicate check and transition into wait.
			std::scoped_lock lock{ compilationSet.compilationMutex };
			backgroundCompilation = value;
			if (value) {
				// Draws ask for their own stages in background mode: the startup precompiles not started yet are dropped.
				compilationSet.totalTasks -= compilationSet.availableTasks.size();
				compilationSet.availableTasks.clear();
				if (compilationSet.totalTasks != 0 &&
					compilationSet.completedTasks + compilationSet.failedTasks >= compilationSet.totalTasks &&
					compilationSet.completionTime.load(std::memory_order_relaxed) == 0) {
					LARGE_INTEGER now;
					QueryPerformanceCounter(&now);
					compilationSet.completionTime.store(now.QuadPart, std::memory_order_relaxed);
				}
			}
		}
		DispatchCompilations();
	}

	void ShaderCache::DeleteDiskCache()
	{
		std::scoped_lock lock{ compilationSet.compilationMutex };
		// Through the store: it holds the index in memory too, and would save it back.
		Util::SharedShaderStore()->Clear();
		logger::info("Deleted disk cache");
	}

	ShaderCache::ShaderCache() = default;

	bool ShaderCache::UseFileWatcher() const
	{
		return useFileWatcher;
	}

	void ShaderCache::SetFileWatcher(bool value)
	{
		auto oldValue = useFileWatcher;
		useFileWatcher = value;
		if (useFileWatcher && !oldValue)
			StartFileWatcher();
		else if (!useFileWatcher && oldValue)
			StopFileWatcher();
	}

	void ShaderCache::StartFileWatcher()
	{
		logger::info("Starting FileWatcher");
		if (!fileWatcher) {
			fileWatcher = new efsw::FileWatcher();
			listener = new UpdateListener();
			// Add a folder to watch, and get the efsw::WatchID
			// Reporting the files and directories changes to the instance of the listener
			watchID = fileWatcher->addWatch("Data\\Shaders", listener, true);
			// Start watching asynchronously the directories
			fileWatcher->watch();
			std::string pathStr = "";
			for (auto path : fileWatcher->directories()) {
				pathStr += std::format("{}; ", path);
			}
			logger::debug("ShaderCache watching for changes in {}", pathStr);
			// Capture listener by value so the thread does not race with StopFileWatcher()
			// nulling this->listener before the thread has had a chance to start.
			auto* capturedListener = listener;
			capturedListener->fileWatcherThread = std::jthread([capturedListener]() {
				capturedListener->processQueue();
			});
		} else {
			logger::debug("ShaderCache already enabled");
		}
	}

	void ShaderCache::StopFileWatcher()
	{
		logger::info("Stopping FileWatcher");
		// Set flag first so processQueue()'s loop condition becomes false before we join.
		useFileWatcher = false;
		if (fileWatcher) {
			fileWatcher->removeWatch(watchID);
			delete fileWatcher;
			fileWatcher = nullptr;
		}
		if (listener) {
			delete listener;
			listener = nullptr;
		}
	}

	bool ShaderCache::UpdateShaderModifiedTime(const std::string& a_type, boolean a_forceUpdate)
	{
		if (!UseFileWatcher())
			return false;
		// Validate the shader type
		if (a_type.empty() || !magic_enum::enum_cast<RE::BSShader::Type>(a_type, magic_enum::case_insensitive).has_value()) {
			return false;  // Invalid type
		}

		std::lock_guard lockGuard(modifiedMapMutex);

		// Check for force update
		if (a_forceUpdate) {
			// Set an artificial timestamp far in the future (100 years)
			auto futureTime = std::chrono::system_clock::now() + std::chrono::hours(24 * 365 * 100);
			modifiedShaderMap.insert_or_assign(a_type, futureTime);
			return true;
		}

		// Otherwise, update with the actual file time
		std::filesystem::path filePath{ SIE::SShaderCache::GetShaderPath(a_type) };
		std::error_code ec;
		const auto writeTime = std::filesystem::last_write_time(filePath, ec);
		if (!ec) {
			auto fileTime = std::chrono::clock_cast<std::chrono::system_clock>(writeTime);

			// Update only if timestamp has changed
			if (!modifiedShaderMap.contains(a_type) || modifiedShaderMap.at(a_type) != fileTime) {
				modifiedShaderMap.insert_or_assign(a_type, fileTime);
				return true;
			}
		}
		return false;
	}

	bool ShaderCache::ShaderModifiedSince(const std::string& a_type, std::chrono::system_clock::time_point a_current)
	{
		if (!UseFileWatcher())
			return false;
		// Validate the shader type
		if (a_type.empty() || !magic_enum::enum_cast<RE::BSShader::Type>(a_type, magic_enum::case_insensitive).has_value()) {
			return false;  // Invalid type
		}

		std::lock_guard lockGuard(modifiedMapMutex);

		// Check if the shader type exists in the map and if its modification time is newer than a_current
		return !modifiedShaderMap.empty() && modifiedShaderMap.contains(a_type) && modifiedShaderMap.at(a_type) > a_current;
	}

	std::string ShaderCache::GetDefinesString(const RE::BSShader& shader, uint32_t descriptor)
	{
		std::array<D3D_SHADER_MACRO, kMaxShaderDefines> defines{};
		SIE::SShaderCache::GetShaderDefines(shader, descriptor, std::span{ defines });

		return SIE::SShaderCache::MergeDefinesString(defines, true);
	}

	/** @brief The shader-class define, the global feature defines, then the permutation's. */
	static std::vector<std::pair<std::string, std::string>> ComposeCompileDefines(ShaderClass shaderClass, std::span<const D3D_SHADER_MACRO> permutation)
	{
		std::vector<std::pair<std::string, std::string>> result;
		if (shaderClass == ShaderClass::Vertex)
			result.emplace_back("VSHADER", "");
		else if (shaderClass == ShaderClass::Pixel)
			result.emplace_back("PSHADER", "");
		else if (shaderClass == ShaderClass::Compute)
			result.emplace_back("CSHADER", "");
		if (const auto stateDefines = globals::state->GetDefines()) {
			for (const auto& define : *stateDefines)
				result.push_back(define);
		}
		for (const auto& define : permutation) {
			if (!define.Name)
				break;
			result.emplace_back(define.Name, define.Definition ? define.Definition : "");
		}
		return result;
	}

	std::vector<std::pair<std::string, std::string>> ShaderCache::GetCompileDefines(const RE::BSShader& shader, ShaderClass shaderClass, uint32_t descriptor)
	{
		std::array<D3D_SHADER_MACRO, kMaxShaderDefines> defines{};
		SIE::SShaderCache::GetShaderDefines(shader, descriptor, std::span{ defines });
		return ComposeCompileDefines(shaderClass, defines);
	}

	std::vector<std::pair<std::string, std::string>> ShaderCache::GetCompileDefines(RE::BSShader::Type type, ShaderClass shaderClass, uint32_t descriptor)
	{
		std::array<D3D_SHADER_MACRO, kMaxShaderDefines> defines{};
		SIE::SShaderCache::GetShaderDefines(type, descriptor, std::span{ defines });
		return ComposeCompileDefines(shaderClass, defines);
	}

	std::vector<std::pair<const char*, const char*>> ShaderCache::GetTechniqueDefines(const RE::BSShader& shader, uint32_t descriptor)
	{
		// The macro strings live in static storage owned by SShaderCache, so the pointers outlive this array.
		std::array<D3D_SHADER_MACRO, kMaxShaderDefines> macros{};
		SIE::SShaderCache::GetShaderDefines(shader, descriptor, std::span{ macros });
		std::vector<std::pair<const char*, const char*>> defines;
		for (const auto& macro : macros) {
			if (!macro.Name)
				break;
			defines.emplace_back(macro.Name, macro.Definition);
		}
		return defines;
	}

	uint64_t ShaderCache::GetCompletedTasks()
	{
		return compilationSet.completedTasks;
	}
	uint64_t ShaderCache::GetFailedTasks()
	{
		return compilationSet.failedTasks;
	}

	uint64_t ShaderCache::GetCurrentFailedCount()
	{
		std::scoped_lock lock(mapMutex);
		// Counted again only after the map changed.
		if (failedCountChanges != shaderMapChanges) {
			failedCount = 0;
			for (const auto& [key, result] : shaderMap) {
				if (result.status == ShaderCompilationTask::Status::Failed) {
					++failedCount;
				}
			}
			failedCountChanges = shaderMapChanges;
		}
		return failedCount;
	}

	uint64_t ShaderCache::GetTotalTasks()
	{
		return compilationSet.totalTasks;
	}
	uint64_t ShaderCache::GetDiskHitTasks()
	{
		return compilationSet.diskHitTasks;
	}
	ShaderCache::ShaderStoreUsage ShaderCache::GetShaderStoreUsage()
	{
		const auto usage = Util::SharedShaderStore()->MeasureArtifacts();
		std::error_code ec;
		const std::filesystem::path relative = Util::ShaderStoreFolder();
		const auto absolute = std::filesystem::absolute(relative, ec);
		return { Util::WStringToString((ec ? relative : absolute).wstring()), usage.count, usage.bytes,
			static_cast<uint64_t>(globals::state->shaderStoreMaxMB.load(std::memory_order_relaxed)) << 20 };
	}

	bool ShaderCache::IsHideErrors()
	{
		return hideError;
	}

	int ShaderCache::GetHeavyTasksInFlight()
	{
		return static_cast<int>(compilationSet.heavyTasksInFlight.load(std::memory_order_relaxed));
	}

	uint64_t ShaderCache::GetSlowTasks()
	{
		return compilationSet.slowTasks.load(std::memory_order_relaxed);
	}

	uint64_t ShaderCache::GetVerySlowTasks()
	{
		return compilationSet.verySlowTasks.load(std::memory_order_relaxed);
	}

	std::vector<CompilationSet::SlowTaskRecord> CompilationSet::GetTopSlowTasks(size_t n) const
	{
		std::lock_guard lock(slowTasksMutex);
		// Partial sort to get the N highest without fully sorting the whole vector.
		std::vector<SlowTaskRecord> result = slowTaskRecords;
		if (result.size() > n) {
			std::partial_sort(result.begin(), result.begin() + n, result.end(),
				[](const SlowTaskRecord& a, const SlowTaskRecord& b) { return a.elapsedMs > b.elapsedMs; });
			result.resize(n);
		} else {
			std::sort(result.begin(), result.end(),
				[](const SlowTaskRecord& a, const SlowTaskRecord& b) { return a.elapsedMs > b.elapsedMs; });
		}
		return result;
	}

	std::vector<CompilationSet::SlowTaskRecord> ShaderCache::GetTopSlowTasks(size_t n)
	{
		return compilationSet.GetTopSlowTasks(n);
	}

	std::optional<CompilationSet::ParallelismStats> CompilationSet::GetParallelismStats() const
	{
		std::vector<SlowTaskRecord> records;
		{
			std::lock_guard lock(slowTasksMutex);
			if (slowTaskRecords.empty()) {
				return std::nullopt;
			}
			records = slowTaskRecords;
		}

		ParallelismStats stats;
		stats.sampleCount = records.size();
		for (const auto& rec : records) {
			stats.workMs += rec.elapsedMs;
			stats.spanMs = std::max(stats.spanMs, rec.elapsedMs);
			stats.avgQueueWaitMs += rec.queueWaitMs;
			stats.maxQueueWaitMs = std::max(stats.maxQueueWaitMs, rec.queueWaitMs);
		}
		stats.avgQueueWaitMs /= static_cast<double>(stats.sampleCount);

		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		int64_t endTime = completionTime.load(std::memory_order_relaxed);
		if (endTime == 0) {
			endTime = now.QuadPart;
		}
		stats.makespanMs = static_cast<double>(endTime - lastReset.QuadPart) * 1000.0 / frequency.QuadPart;

		if (stats.spanMs > 0.0) {
			stats.avgParallelism = stats.workMs / stats.spanMs;
		}
		if (stats.makespanMs > 0.0) {
			stats.infiniteCoreEfficiency = stats.spanMs / stats.makespanMs;
			stats.infiniteCoreGapPercent = std::max(0.0, 100.0 * (1.0 - stats.infiniteCoreEfficiency));
		}

		return stats;
	}

	std::optional<CompilationSet::ParallelismStats> ShaderCache::GetParallelismStats()
	{
		return compilationSet.GetParallelismStats();
	}

	void ShaderCache::ClearShaderMap(RE::BSShader::Type a_type)
	{
		std::string_view shaderTypeStr = magic_enum::enum_name(a_type);

		std::unique_lock lockM{ SIE::ShaderCache::mapMutex };
		logger::debug("Clearing shaderMap of {}", shaderTypeStr);
		++shaderMapChanges;
		for (auto it = shaderMap.begin(); it != shaderMap.end();) {
			auto typeInKey = SIE::SShaderCache::GetTypeFromShaderString(it->first);
			if (typeInKey == shaderTypeStr) {
				it = shaderMap.erase(it);
			} else {
				++it;
			}
		}
	}

	void ShaderCache::InsertModifiedShaderMap(const std::string& a_shader, std::chrono::time_point<std::chrono::system_clock> a_time)
	{
		std::lock_guard lockGuard(modifiedMapMutex);
		modifiedShaderMap.insert_or_assign(a_shader, a_time);
	}

	std::chrono::time_point<std::chrono::system_clock> ShaderCache::GetModifiedShaderMapTime(const std::string& a_shader)
	{
		std::lock_guard lockGuard(modifiedMapMutex);
		return modifiedShaderMap.at(a_shader);
	}

	void ShaderCache::ToggleErrorMessages()
	{
		hideError = !hideError;
	}

	uint32_t ShaderCache::GetCompilationJobLimit()
	{
		// A compile job may wait for work in the normal arena (DCLF's stages build there while its precompile holds the job), and a
		// waiting job holds its worker. So the jobs leave the normal arena its width.
		const auto& executor = RenderGraph::Frame::SharedExecutor();
		const unsigned workers = executor.Workers(), preparation = executor.Workers(RenderGraph::Frame::Executor::Preparation.domain);
		return (std::min)(executor.BackgroundLimit(), (std::max)(1u, workers > preparation ? workers - preparation : 1u));
	}

	void ShaderCache::DispatchCompilations()
	{
		// Frees the job's slot when the job goes, also when the scheduler drops it unstarted (a cancelled scope).
		struct Slot
		{
			CompilationSet& set;
			bool started = false;
			bool refused = false;
			~Slot()
			{
				if (!refused)
					set.ReleaseDispatchSlot(started);
			}
		};
		auto& executor = RenderGraph::Frame::SharedExecutor();
		org::async::Scope scope;
		uint32_t count = 0;
		{
			std::scoped_lock lock{ compilationSet.compilationMutex };
			if (compilationStopped)
				return;
			if (!compileScope)
				compileScope = executor.CreateScope("CS shader compiles");
			scope = compileScope;
			const uint32_t limit = GetCompilationJobLimit();
			const size_t queued = compilationSet.QueuedWorkLocked();
			while (compilationSet.dispatchedTasksInFlight.load(std::memory_order_relaxed) < limit && compilationSet.jobsNotStarted < queued) {
				compilationSet.dispatchedTasksInFlight.fetch_add(1, std::memory_order_relaxed);
				++compilationSet.jobsNotStarted;
				++count;
			}
		}
		// Outside the lock: a slot that goes releases itself under it.
		for (uint32_t i = 0; i < count; ++i) {
			auto slot = std::make_shared<Slot>(compilationSet);
			const bool accepted = executor.Dispatch(scope, RenderGraph::Frame::Executor::Background, org::async::TaskDispatch::Cpu, "CS shader compile",
				[this, slot](const org::async::TaskContext& a_context) {
					auto next = [&] {
						std::scoped_lock lock{ compilationSet.compilationMutex };
						slot->started = true;
						--compilationSet.jobsNotStarted;
						return compilationSet.TakeNextLocked();
					}();
					if (!next)
						return;
					std::visit([&](auto&& work) {
						using T = std::decay_t<decltype(work)>;
						if constexpr (std::is_same_v<T, ShaderCompilationTask>)
							ProcessCompilationSet(a_context, std::move(work));
						else
							work();
					},
						std::move(*next));
				});
			if (!accepted) {
				// Only while the process shuts down: the slots this call took and did not hand on go back.
				slot->refused = true;
				const uint32_t left = count - i;
				{
					std::scoped_lock lock{ compilationSet.compilationMutex };
					compilationSet.dispatchedTasksInFlight.fetch_sub(left, std::memory_order_relaxed);
					compilationSet.jobsNotStarted -= left;
				}
				logger::warn("The scheduler refused {} shader compile jobs", left);
				return;
			}
		}
	}

	void ShaderCache::ProcessCompilationSet(const org::async::TaskContext& a_context, SIE::ShaderCompilationTask task)
	{
		if (a_context.StopRequested()) {
			return;
		}

		const auto taskKey = task.GetString();

		LARGE_INTEGER start, end, freq;
		QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&start);
		const double queueWaitMs = task.GetEnqueuedQpc() > 0 ?
		                               static_cast<double>(start.QuadPart - task.GetEnqueuedQpc()) * 1000.0 / freq.QuadPart :
		                               0.0;

		try {
			task.Perform();
		} catch (const std::exception& e) {
			logger::error("Unhandled exception compiling shader task {}: {}", taskKey, e.what());
		} catch (...) {
			logger::error("Unhandled non-standard exception compiling shader task {}", taskKey);
		}

		QueryPerformanceCounter(&end);
		const double elapsedMs = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart;
		// Use saturating math: without a lock, Clear() can zero totalTasks while completedTasks
		// still reads high briefly, which would otherwise underflow uint64_t (logs as ~2^64-1).
		const uint64_t total = compilationSet.totalTasks.load(std::memory_order_relaxed);
		const uint64_t done = compilationSet.completedTasks.load(std::memory_order_relaxed) +
		                      compilationSet.failedTasks.load(std::memory_order_relaxed);
		// This task has already finished running, but Complete(task) has not yet updated the counters.
		// Include the current task in the local progress snapshot so the logged remaining count is accurate.
		const uint64_t doneIncludingCurrent = (done < total) ? (done + 1) : total;
		const uint64_t remaining = (total > doneIncludingCurrent) ? (total - doneIncludingCurrent) : 0;

		// Proxy for permutation complexity: descriptor low 32 bits from GetId(); popcount = active defines.
		// Shader file size provides a secondary signal for source complexity.
		const auto descriptorComplexity = std::popcount(static_cast<uint32_t>(task.GetId()));
		uintmax_t sourceBytes = 0;
		{
			// GetString() format: "fxpFilename:ShaderClass:defines" — filename is before the first colon.
			const auto& taskStr = taskKey;
			const auto sep = taskStr.find(':');
			if (sep != std::string::npos) {
				const auto shaderName = taskStr.substr(0, sep);
				if (auto path = SIE::SShaderCache::GetShaderPath(shaderName); !path.empty()) {
					std::error_code ec;
					sourceBytes = std::filesystem::file_size(path, ec);
				}
			}
		}

		// Debug: full per-task record for post-mortem straggler analysis.
		logger::debug("[ShaderTiming] {:.0f}ms | queue_wait={:.0f}ms | remaining={} | defines={} | src={}B | prio={} | tid={} | {}",
			elapsedMs, queueWaitMs, remaining, descriptorComplexity, sourceBytes,
			task.GetPriority(), GetCurrentThreadId(), taskKey);

		constexpr double kSlowMs = 2000.0;
		constexpr double kVerySlowMs = 8000.0;

		// Record every task for post-mortem analysis and developer UI (top-N display).
		{
			std::lock_guard lock(compilationSet.slowTasksMutex);
			compilationSet.slowTaskRecords.push_back({ taskKey, elapsedMs, queueWaitMs, task.GetPriority(),
				static_cast<int>(descriptorComplexity), sourceBytes });
		}

		if (elapsedMs >= kVerySlowMs) {
			compilationSet.verySlowTasks++;
			compilationSet.slowTasks++;
			logger::info("[ShaderTiming] Very slow {:.0f}ms | queue_wait={:.0f}ms | remaining={} | defines={} | src={}B | prio={} | {}",
				elapsedMs, queueWaitMs, remaining, descriptorComplexity, sourceBytes, task.GetPriority(), taskKey);
		} else if (elapsedMs >= kSlowMs) {
			compilationSet.slowTasks++;
			logger::debug("[ShaderTiming] Slow {:.0f}ms | queue_wait={:.0f}ms | remaining={} | defines={} | src={}B | prio={} | {}",
				elapsedMs, queueWaitMs, remaining, descriptorComplexity, sourceBytes, task.GetPriority(), taskKey);
		}

		if (a_context.StopRequested()) {
			return;
		}

		compilationSet.Complete(task);
	}

	ShaderCompilationTask::ShaderCompilationTask(ShaderClass aShaderClass,
		const RE::BSShader& aShader,
		uint32_t aDescriptor) :
		shaderClass(aShaderClass),
		shader(aShader), descriptor(aDescriptor),
		cachedPriority(ComputePriority(aShaderClass, aShader, aDescriptor))
	{}

	void ShaderCompilationTask::Perform() const
	{
		ZoneScoped;
#ifdef TRACY_ENABLE
		if (TracyIsConnected) {
			const auto taskString = GetString();
			ZoneText(taskString.c_str(), taskString.size());
		}
#endif

		DrawcallLimitFix::StageOutcome outcome{ .built = false };
		try {
			outcome = DrawcallLimitFix::PrecompileShader(shader, shaderClass == ShaderClass::Pixel, descriptor);
		} catch (const std::exception& e) {
			logger::error("[DCLF] shader precompile failed: {}", e.what());
		}
		ShaderCache::Instance().AddBuiltStages(shaderClass, shader, descriptor, outcome.built, outcome.fromStore);
	}

	size_t ShaderCompilationTask::GetId() const
	{
		return descriptor + (static_cast<size_t>(shader.shaderType.get()) << 32) +
		       (static_cast<size_t>(shaderClass) << 60);
	}

	std::string ShaderCompilationTask::GetString() const
	{
		return SIE::SShaderCache::GetShaderString(shaderClass, shader, descriptor, true);
	}

	bool ShaderCompilationTask::operator==(const ShaderCompilationTask& other) const
	{
		return GetId() == other.GetId();
	}

	int ShaderCompilationTask::ComputePriority(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor)
	{
		int priority = 0;
		const auto type = shader.shaderType.get();

		// Base priority by shader type — Lighting is consistently the slowest
		// (123KB source, 12s+ compile), followed by Effect (~31KB, up to 12s).
		switch (type) {
		case RE::BSShader::Type::Lighting:
			priority += 1000;
			break;
		case RE::BSShader::Type::Effect:
			priority += 500;
			break;
		case RE::BSShader::Type::Water:
			priority += 300;
			break;
		default:
			break;
		}

		// Pixel shaders compile significantly slower than vertex shaders
		if (shaderClass == ShaderClass::Pixel)
			priority += 200;

		// More active descriptor bits → more #defines → more code paths for the compiler
		priority += std::popcount(descriptor) * 30;

		// Known heavy Lighting techniques and flags from straggler analysis
		if (type == RE::BSShader::Type::Lighting) {
			const auto technique = ShaderCache::GetLightingTechnique(descriptor);

			// LANDSCAPE techniques (MTLand, MTLandLODBlend) are among the heaviest
			// due to multi-texture blending codegen — regularly 60-130s compile times
			if (technique == ShaderCache::LightingShaderTechniques::MTLand ||
				technique == ShaderCache::LightingShaderTechniques::MTLandLODBlend)
				priority += 500;
			if (technique == ShaderCache::LightingShaderTechniques::Parallax ||
				technique == ShaderCache::LightingShaderTechniques::ParallaxOcc)
				priority += 300;
			if (technique == ShaderCache::LightingShaderTechniques::Eye)
				priority += 200;
			if (technique == ShaderCache::LightingShaderTechniques::MultilayerParallax)
				priority += 200;

			// TRUE_PBR and ANISO_LIGHTING are the dominant cost drivers,
			// especially in combination with LANDSCAPE (115-130s observed)
			if (descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::TruePbr))
				priority += 500;
			if (descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::AnisoLighting))
				priority += 300;
			// Deferred adds extra codegen overhead
			if (descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::Deferred))
				priority += 200;

			// LANDSCAPE + TRUE_PBR combination triggers extreme register pressure
			// (6x unrolled texture layers * PBR params = 30+ textures, 180s+ compile)
			if ((technique == ShaderCache::LightingShaderTechniques::MTLand ||
					technique == ShaderCache::LightingShaderTechniques::MTLandLODBlend) &&
				(descriptor & static_cast<uint32_t>(ShaderCache::LightingShaderFlags::TruePbr)))
				priority += 500;
		}

		return priority;
	}

	std::optional<std::variant<ShaderCompilationTask, std::function<void()>>> CompilationSet::TakeNextLocked()
	{
		// Direct jobs first: they ran on the pool at once, beside the matrix's tasks.
		if (!directTasks.empty()) {
			auto work = std::move(directTasks.front());
			directTasks.pop_front();
			return std::variant<ShaderCompilationTask, std::function<void()>>(std::in_place_index<1>, std::move(work));
		}
		if (!availableTasks.empty()) {
			// Startup policy: keep dispatching the hardest queued work first.
			// This preserves the existing priority score while preventing light tasks
			// from bypassing queued heavy shaders and stretching the tail.
			auto bestIt = std::prev(availableTasks.end());
			ShaderCompilationTask task = *bestIt;
			availableTasks.erase(bestIt);

			if (task.GetPriority() >= kHeavyPriorityThreshold) {
				heavyTasksInFlight.fetch_add(1, std::memory_order_relaxed);
			}

			tasksInProgress.insert(task);
			return std::variant<ShaderCompilationTask, std::function<void()>>(std::in_place_index<0>, task);
		}

		return std::nullopt;
	}

	void CompilationSet::ReleaseDispatchSlot(bool a_started)
	{
		{
			std::scoped_lock lock(compilationMutex);
			if (!a_started)
				--jobsNotStarted;
			dispatchedTasksInFlight.fetch_sub(1, std::memory_order_relaxed);
		}
		globals::shaderCache->DispatchCompilations();
	}

	void CompilationSet::EnqueueDirect(std::function<void()> work)
	{
		{
			std::scoped_lock lock(compilationMutex);
			directTasks.push_back(std::move(work));
		}
		globals::shaderCache->DispatchCompilations();
	}

	void CompilationSet::Add(const ShaderCompilationTask& task)
	{
		std::unique_lock lock(compilationMutex);
		if (globals::shaderCache->backgroundCompilation)
			return;
		auto inProgressIt = tasksInProgress.find(task);
		auto processedIt = processedTasks.find(task);
		if (inProgressIt == tasksInProgress.end() && processedIt == processedTasks.end() && !globals::shaderCache->IsShaderCompleted(task)) {
			LARGE_INTEGER now;
			QueryPerformanceCounter(&now);
			auto queuedTask = task;
			queuedTask.SetEnqueuedQpc(now.QuadPart);
			const bool wasAdded = availableTasks.insert(queuedTask).second;
			bool batchStarted = false;
			if (wasAdded) {
				// Counted inside the lock, with the task, so that IsCompiling() never reads the new work as done.
				const uint64_t doneTasks = completedTasks.load(std::memory_order_relaxed) +
				                           failedTasks.load(std::memory_order_relaxed);
				const uint64_t prevTotal = totalTasks.load(std::memory_order_relaxed);

				// If every previously-known task is done (either a fresh session after
				// Clear(), or a burst of disk-cache hits drained the queue before all
				// shader requests had been submitted), restart the session clock so that
				// the elapsed time is accurate for the new batch of work.
				if (doneTasks >= prevTotal) {
					QueryPerformanceCounter(&lastReset);
					lastCalculation = lastReset;
					batchStarted = true;
				}

				// If compilation was previously marked complete (prematurely, because a
				// disk-cache burst completed all known tasks before further shaders were
				// submitted), clear the completion timestamp.  This lets the timer keep
				// running and allows the true final completion to be recorded later.
				if (completionTime.load(std::memory_order_relaxed) != 0) {
					completionTime.store(0, std::memory_order_relaxed);
				}

				totalTasks++;
			}
			lock.unlock();
			// Info, with the completion below: a run can tell from the log whether compilation is still going.
			if (batchStarted)
				logger::info("Compilation started");
			if (wasAdded) {
				globals::shaderCache->DispatchCompilations();
			}
		}
	}

	/**
	 * @brief Marks a shader compilation task as complete and updates compilation state.
	 *
	 * Updates task completion counters, tracks compilation timing and cache behavior,
	 * detects batch-level completion, and emits notifications and events when the
	 * entire compilation session finishes.
	 *
	 * @param task The compilation task that has completed.
	 */
	void CompilationSet::Complete(const ShaderCompilationTask& task)
	{
		auto& cache = ShaderCache::Instance();
		auto key = task.GetString();
		const bool compiled = cache.IsShaderCompleted(key);

		bool shouldLogCompletion = false;
		double completionTimeMs = 0.0;
		uint64_t completedCount = 0;
		uint64_t failedCount = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		// Snapshot of the counters latched under the lock at the moment completion is
		// detected, so the emitted event reflects that exact state — not whatever a
		// concurrent Complete()/Clear() may have changed it to after we release the lock.
		uint64_t completedSnapshot = 0;
		uint64_t failedSnapshot = 0;
		uint64_t totalSnapshot = 0;
#endif

		// Determine whether this task was resolved from the disk cache or actually compiled.
		bool wasDiskHit = cache.IsShaderLoadedFromDisk(key);

		// Perform all completion operations under one mutex acquisition
		{
			std::scoped_lock lock(compilationMutex);

			// A task taken before a Clear() is no longer in progress, and the counters no longer have it. Its stages may come from
			// the source or defines the clear was for, so it stays eligible for the next request.
			if (!tasksInProgress.erase(task))
				return;
			processedTasks.insert(task);

			// Update task counters
			if (compiled) {
				logger::debug("Compiling Task succeeded: {}", key);
				completedTasks++;
			} else {
				failedTasks++;
			}

			if (wasDiskHit)
				diskHitTasks++;

			// Track heavy task completion for P-core concurrency limiting
			if (task.GetPriority() >= kHeavyPriorityThreshold) {
				auto current = heavyTasksInFlight.load(std::memory_order_relaxed);
				while (current > 0 &&
					   !heavyTasksInFlight.compare_exchange_weak(current, current - 1,
						   std::memory_order_relaxed,
						   std::memory_order_relaxed)) {
				}
			}

			// Update timing
			LARGE_INTEGER now;
			QueryPerformanceCounter(&now);
			totalTime.QuadPart += now.QuadPart - lastCalculation.QuadPart;
			lastCalculation = now;

			// Check if compilation is complete and set completion time if needed
			if (completionTime.load(std::memory_order_relaxed) == 0 && completedTasks + failedTasks >= totalTasks) {
				completionTime.store(now.QuadPart, std::memory_order_relaxed);
				completionTimeMs = static_cast<double>(now.QuadPart - lastReset.QuadPart) * 1000.0 / frequency.QuadPart;
				shouldLogCompletion = true;
				completedCount = completedTasks.load(std::memory_order_relaxed);
				failedCount = failedTasks.load(std::memory_order_relaxed);
#ifdef DEVBENCH_BRIDGE_ENABLED
				completedSnapshot = completedTasks.load(std::memory_order_relaxed);
				failedSnapshot = failedTasks.load(std::memory_order_relaxed);
				totalSnapshot = totalTasks.load(std::memory_order_relaxed);
#endif
			}
		}

		// Every failure the player sees counted has a line here, also one no compile error explains.
		if (!compiled)
			logger::error("Shader task counted as failed (its state is {}): {}", magic_enum::enum_name(cache.GetShaderStatus(key)), key);

		// Log completion outside the lock
		if (shouldLogCompletion) {
			logger::info("Compilation completed in {}: {} built or loaded, {} failed", GetHumanTime(completionTimeMs), completedCount, failedCount);
			Util::FinishShaderStoreBatch("shader compilation");
			// The workers are free from here until the game's data has loaded.
			globals::features::drawcallLimitFix.PreparePipelineStages();

#ifdef DEVBENCH_BRIDGE_ENABLED
			// A compilation batch finished (initial build OR a hot-reload recompile).
			// Emit one summary event so a benchmark scenario can split its A/B window
			// precisely on the moment a recompiled shader went live, and detect failures
			// without polling. Guarded on the devbench host being present.
			if (auto* dvb = DevBenchAPI::GetDevBenchInterface001()) {
				const nlohmann::json payload{
					{ "completedTasks", completedSnapshot },
					{ "failedTasks", failedSnapshot },
					{ "totalTasks", totalSnapshot },
					{ "durationMs", completionTimeMs },
				};
				const std::string dumped = payload.dump();
				dvb->EmitEvent("communityshaders.shaderRecompiled", dumped.c_str());
			}
#endif
		}
	}

	void CompilationSet::Clear()
	{
		std::scoped_lock lock(compilationMutex);
		availableTasks.clear();
		// Direct jobs are kept: each counts as compiling until it returns (RunCompileJob).
		tasksInProgress.clear();
		processedTasks.clear();
		totalTasks = 0;
		completedTasks = 0;
		failedTasks = 0;
		diskHitTasks = 0;
		slowTasks = 0;
		verySlowTasks = 0;
		heavyTasksInFlight = 0;
		QueryPerformanceCounter(&lastReset);
		QueryPerformanceCounter(&lastCalculation);
		completionTime = 0;  // Reset completion time
		totalTime = {};
		{
			std::lock_guard slowLock(slowTasksMutex);
			slowTaskRecords.clear();
		}
	}

	std::string CompilationSet::GetHumanTime(double a_totalMs)
	{
		return Util::FormatDuration(a_totalMs);
	}

	std::string CompilationSet::GetStatsString(bool a_timeOnly)
	{
		// Calculate elapsed time since compilation started
		LARGE_INTEGER currentTime;
		QueryPerformanceCounter(&currentTime);

		// Use completion time if compilation is finished, otherwise current time
		int64_t endTime = (completionTime.load(std::memory_order_relaxed) != 0) ? completionTime.load(std::memory_order_relaxed) : currentTime.QuadPart;
		double totalMs = static_cast<double>(endTime - lastReset.QuadPart) * 1000.0 / frequency.QuadPart;

		if (a_timeOnly)
			return GetHumanTime(totalMs);

		return fmt::format("{}/{} (successful/total)\tfailed: {}\tdisk cache: {}\nElapsed Time: {}",
			(std::uint64_t)completedTasks,
			(std::uint64_t)totalTasks,
			(std::uint64_t)failedTasks,
			(std::uint64_t)diskHitTasks,
			GetHumanTime(totalMs));
	}

	void UpdateListener::UpdateCache(const std::filesystem::path& filePath, SIE::ShaderCache* cache, bool& clearCache, bool& fileDone)
	{
		fileDone = true;
		// Skip directories
		std::error_code fsError;
		if (std::filesystem::is_directory(filePath, fsError) || fsError) {
			return;
		}
		// Extract file components
		const std::string extension = filePath.extension().string();
		const std::string shaderTypeString = filePath.stem().string();
		std::chrono::time_point<std::chrono::system_clock> modifiedTime{};
		auto shaderType = magic_enum::enum_cast<RE::BSShader::Type>(shaderTypeString, magic_enum::case_insensitive);
		// Check if the file exists and get its modified time
		const auto writeTime = std::filesystem::last_write_time(filePath, fsError);
		if (fsError)
			return;
		modifiedTime = std::chrono::clock_cast<std::chrono::system_clock>(writeTime);

		// Ensure the file is not a directory and is a valid shader file (.hlsl)
		std::string lowerExtension = extension;
		std::transform(lowerExtension.begin(), lowerExtension.end(), lowerExtension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		// The render graph's live pipelines (its compute programs, Drawcall Limit Fix's graphics pipelines) build from the same tree
		// (docs/development/dclf-hot-reload.md): an edited shader rebuilds those built from it, an include every one, at the next present.
		// DCLF's and the scene renderer's own shaders (Data/Shaders/DrawcallLimitFix/, SceneRenderer/) have no entry here: an .hlsl there
		// leaves this cache alone.
		if (lowerExtension == ".hlsl" || lowerExtension == ".hlsli" || lowerExtension == ".h") {
			// Before anything asks for a rebuild: the store must see this file's new contents.
			Util::BeginShaderStoreGeneration();
			RenderGraphRuntime::RequestShaderReload(filePath.generic_string());
			std::string lowerPath = filePath.generic_string();
			std::transform(lowerPath.begin(), lowerPath.end(), lowerPath.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (lowerExtension == ".hlsl" && (lowerPath.find("/drawcalllimitfix/") != std::string::npos || lowerPath.find("/scenerenderer/") != std::string::npos)) {
				logger::info("Shader watcher: {} is Drawcall Limit Fix's; its pipelines are rebuilt, the shader cache kept", filePath.string());
				fileDone = false;
				return;
			}
		}
		if (lowerExtension == ".hlsl") {
			// Update cache with the modified shader
			cache->InsertModifiedShaderMap(shaderTypeString, modifiedTime);

			// Attempt to mark the shader for recompilation
			bool foundPath = cache->Clear(filePath.string());

			if (!foundPath) {
				// File was not found in the the map so check its shader type
				std::string parentDirName = filePath.parent_path().filename().string();
				std::transform(parentDirName.begin(), parentDirName.end(), parentDirName.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

				// Check if the parent directory name matches "shaders" in a case-insensitive way
				if (lowerExtension == ".hlsl" && parentDirName == "shaders" && shaderType.has_value()) {
					cache->Clear(shaderType.value());
				} else {
					// If it's not specifically handled, clear all cache
					clearCache = true;
				}
			}
		}
		// Indicate that file processing is not yet complete
		fileDone = false;
	}

	void UpdateListener::processQueue()
	{
		SetThreadDescription(GetCurrentThread(), L"CS shader file watcher");
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		std::unique_lock lock(actionMutex, std::defer_lock);
		auto cache = globals::shaderCache;
		while (cache->UseFileWatcher()) {
			lock.lock();
			if (!queue.empty()) {
				bool clearCache = false;
				for (fileAction fAction : queue) {
					// This thread has no outer handler, so a path the filesystem or a narrow conversion
					// rejects must not escape: skip that file and keep watching. Logs use UTF-8, which
					// cannot fail, unlike path::string() on characters outside the ANSI code page.
					try {
						const std::filesystem::path filePath = std::filesystem::path(std::format("{}\\{}", fAction.dir, fAction.filename));
						const std::string pathText = Util::PathHelpers::ToUtf8(filePath);
						bool fileDone = false;
						switch (fAction.action) {
						case efsw::Actions::Add:
							logger::debug("Detected Added path {}", pathText);
							UpdateCache(filePath, cache, clearCache, fileDone);
							break;
						case efsw::Actions::Delete:
							logger::debug("Detected Deleted path {}", pathText);
							break;
						case efsw::Actions::Modified:
							{
								std::error_code fsError;
								if (!std::filesystem::is_directory(filePath, fsError)) {
									logger::debug("Detected Changed path {}", pathText);
								}
							}
							UpdateCache(filePath, cache, clearCache, fileDone);
							break;
						case efsw::Actions::Moved:
							logger::debug("Detected Moved path {}", pathText);
							break;
						default:
							logger::error("Filewatcher received invalid action {}", magic_enum::enum_name(fAction.action));
						}
					} catch (const std::exception& e) {
						logger::warn("Filewatcher skipped a change in {}: {}", fAction.dir, e.what());
					}
				}
				if (clearCache)
					cache->RequestClear();
				queue.clear();
			}
			lock.unlock();
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		queue.clear();
	}

	void UpdateListener::handleFileAction(efsw::WatchID watchid, const std::string& dir, const std::string& filename, efsw::Action action, std::string oldFilename)
	{
		std::lock_guard lock(actionMutex);
		if (queue.empty() || queue.back().action != action ||
			queue.back().filename != filename || queue.back().dir != dir ||
			queue.back().oldFilename != oldFilename || queue.back().watchID != watchid) {
			// only add if not a duplicate; esfw is very spammy
			queue.push_back({ watchid, dir, filename, action, oldFilename });
		}
	}
}
