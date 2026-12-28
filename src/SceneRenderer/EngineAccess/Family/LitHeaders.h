#pragma once

// The inputs that a forward draw lit like the scene takes besides its material: the header textures and buffers CS binds for its
// features, Light Limit Fix's block and the directional shadow record. Water.hlsl and Particle.hlsl declare them in this order.

#include "EnginePorts/Textures/GpuTextures.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace SceneRenderer::Family::LitHeaders
{
	/**
	 * @brief The header registers the pixel stage reads by handle, in the EXTERN order of WATER_ORG_RESOURCES and
	 * PARTICLE_ORG_RESOURCES. The directional shadow record (t98) is a latch region instead, between 77 and 102 in the push block.
	 */
	inline constexpr std::array<std::uint32_t, 20> kRegisters{ 17, 18, 19, 22, 25, 26, 30, 31, 35, 36, 37, 50, 51, 52, 60, 70, 76, 77, 102, 103 };

	/** @brief Each header register's declared dimension. A buffer is read only when published. */
	inline constexpr std::array<DCLF::GpuTextures::ViewKind, 20> kKinds{
		DCLF::GpuTextures::ViewKind::Texture2D,       // t17 DepthTexture
		DCLF::GpuTextures::ViewKind::Texture2D,       // t18 SharedShadowMap
		DCLF::GpuTextures::ViewKind::Texture3D,       // t19 the fog's near volume
		DCLF::GpuTextures::ViewKind::Texture3D,       // t22 the fog's far volume
		DCLF::GpuTextures::ViewKind::Cube,            // t25 CloudShadowsTexture
		DCLF::GpuTextures::ViewKind::Cube,            // t26 CloudSelfShadowTexture
		DCLF::GpuTextures::ViewKind::Cube,            // t30 EnvReflectionsTexture
		DCLF::GpuTextures::ViewKind::Cube,            // t31 EnvTexture
		DCLF::GpuTextures::ViewKind::Buffer,          // t35 lights
		DCLF::GpuTextures::ViewKind::Buffer,          // t36 lightList
		DCLF::GpuTextures::ViewKind::Buffer,          // t37 lightGrid
		DCLF::GpuTextures::ViewKind::Texture3D,       // t50 SkylightingProbeArray
		DCLF::GpuTextures::ViewKind::Texture3D,       // t51 SkylightingProbeCoverage
		DCLF::GpuTextures::ViewKind::Texture2D,       // t52 SkylightingZenithDepth
		DCLF::GpuTextures::ViewKind::Texture2D,       // t60 ShadowHeightTexture
		DCLF::GpuTextures::ViewKind::Texture2D,       // t70 TexPrecipOcclusion
		DCLF::GpuTextures::ViewKind::Texture2D,       // t76 EnvIBLTexture
		DCLF::GpuTextures::ViewKind::Texture2D,       // t77 SkyIBLTexture
		DCLF::GpuTextures::ViewKind::Buffer,          // t102 LocalShadows
		DCLF::GpuTextures::ViewKind::Texture2DArray,  // t103 LocalShadowMaps
	};

	/** @brief The headers before the directional shadow record in the push block. */
	inline constexpr std::size_t kBeforeShadow = 18;

	/** @brief Light Limit Fix's PS b3 (StrictLightDataValues), 32 bytes. */
	inline constexpr std::size_t kStrictLightBytes = 32;

	/** @brief DirectionalShadowLightData (t98), 352 bytes. */
	inline constexpr std::size_t kDirectionalShadowBytes = 352;
}
