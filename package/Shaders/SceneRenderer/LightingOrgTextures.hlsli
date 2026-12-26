#ifndef SCENERENDERER_LIGHTINGORGTEXTURES_HLSLI
#define SCENERENDERER_LIGHTINGORGTEXTURES_HLSLI

// Lighting.hlsl's texture and sampler registers in the ORG build, from the heap (LIGHTING_SRV, LIGHTING_SAMPLER).
LIGHTING_SAMPLER(SamplerState, SampTerrainParallaxSampler, 1)

#if defined(LANDSCAPE)

LIGHTING_SAMPLER(SamplerState, SampColorSampler, 0)

#	define SampLandColor2Sampler SampColorSampler
#	define SampLandColor3Sampler SampColorSampler
#	define SampLandColor4Sampler SampColorSampler
#	define SampLandColor5Sampler SampColorSampler
#	define SampLandColor6Sampler SampColorSampler
#	define SampNormalSampler SampColorSampler
#	define SampLandNormal2Sampler SampColorSampler
#	define SampLandNormal3Sampler SampColorSampler
#	define SampLandNormal4Sampler SampColorSampler
#	define SampLandNormal5Sampler SampColorSampler
#	define SampLandNormal6Sampler SampColorSampler
#	define SampRMAOSSampler SampColorSampler
#	define SampLandRMAOS2Sampler SampColorSampler
#	define SampLandRMAOS3Sampler SampColorSampler
#	define SampLandRMAOS4Sampler SampColorSampler
#	define SampLandRMAOS5Sampler SampColorSampler
#	define SampLandRMAOS6Sampler SampColorSampler

#else

LIGHTING_SAMPLER(SamplerState, SampColorSampler, 0)

#	define SampNormalSampler SampColorSampler

#	if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
LIGHTING_SAMPLER(SamplerState, SampSpecularSampler, 2)
#	endif
#	if defined(FACEGEN)
LIGHTING_SAMPLER(SamplerState, SampTintSampler, 3)
LIGHTING_SAMPLER(SamplerState, SampDetailSampler, 4)
#	elif defined(PARALLAX)
LIGHTING_SAMPLER(SamplerState, SampParallaxSampler, 3)
#	elif defined(PROJECTED_UV) && !defined(SPARKLE)
LIGHTING_SAMPLER(SamplerState, SampProjDiffuseSampler, 3)
#	endif

#	if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
LIGHTING_SAMPLER(SamplerState, SampEnvSampler, 4)
LIGHTING_SAMPLER(SamplerState, SampEnvMaskSampler, 5)
#	endif

#	if defined(TRUE_PBR) && !defined(FACEGEN)
LIGHTING_SAMPLER(SamplerState, SampParallaxSampler, 4)
#	endif
#	if defined(TRUE_PBR)
LIGHTING_SAMPLER(SamplerState, SampRMAOSSampler, 5)
#	endif

LIGHTING_SAMPLER(SamplerState, SampGlowSampler, 6)

#	if defined(PROJECTED_MLP)
// The inner layer shares the diffuse texture's material clamp and filtering.
#		define SampLayerSampler SampColorSampler
LIGHTING_SAMPLER(SamplerState, SampProjNormalSampler, 8)
#	elif defined(MULTI_LAYER_PARALLAX)
LIGHTING_SAMPLER(SamplerState, SampLayerSampler, 8)
#	elif defined(PROJECTED_UV) && !defined(SPARKLE)
LIGHTING_SAMPLER(SamplerState, SampProjNormalSampler, 8)
#	endif

LIGHTING_SAMPLER(SamplerState, SampBackLightSampler, 9)

#	if defined(PROJECTED_UV)
LIGHTING_SAMPLER(SamplerState, SampProjDetailSampler, 10)
#	endif

LIGHTING_SAMPLER(SamplerState, SampCharacterLightProjNoiseSampler, 11)
LIGHTING_SAMPLER(SamplerState, SampRimSoftLightWorldMapOverlaySampler, 12)

#	if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
LIGHTING_SAMPLER(SamplerState, SampWorldMapOverlaySnowSampler, 13)
#	endif

#endif

#if defined(LODLANDNOISE)
LIGHTING_SAMPLER(SamplerState, SampLandLodNoiseSampler, 15)
#endif

LIGHTING_SAMPLER(SamplerState, SampShadowMaskSampler, 14)

#if defined(LANDSCAPE)

LIGHTING_SRV(Texture2D<float4>, TexColorSampler, 0)
LIGHTING_SRV(Texture2D<float4>, TexLandColor2Sampler, 1)
LIGHTING_SRV(Texture2D<float4>, TexLandColor3Sampler, 2)
LIGHTING_SRV(Texture2D<float4>, TexLandColor4Sampler, 3)
LIGHTING_SRV(Texture2D<float4>, TexLandColor5Sampler, 4)
LIGHTING_SRV(Texture2D<float4>, TexLandColor6Sampler, 5)
LIGHTING_SRV(Texture2D<float4>, TexNormalSampler, 7)
LIGHTING_SRV(Texture2D<float4>, TexLandNormal2Sampler, 8)
LIGHTING_SRV(Texture2D<float4>, TexLandNormal3Sampler, 9)
LIGHTING_SRV(Texture2D<float4>, TexLandNormal4Sampler, 10)
LIGHTING_SRV(Texture2D<float4>, TexLandNormal5Sampler, 11)
LIGHTING_SRV(Texture2D<float4>, TexLandNormal6Sampler, 12)

LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp0Sampler, 92)
LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp1Sampler, 93)
LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp2Sampler, 94)
LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp3Sampler, 95)
LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp4Sampler, 96)
LIGHTING_SRV(Texture2D<float4>, TexLandTHDisp5Sampler, 97)

#	if defined(TRUE_PBR)

LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement0Sampler, 80)
LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement1Sampler, 81)
LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement2Sampler, 82)
LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement3Sampler, 83)
LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement4Sampler, 84)
LIGHTING_SRV(Texture2D<float4>, TexLandDisplacement5Sampler, 85)

LIGHTING_SRV(Texture2D<float4>, TexRMAOSSampler, 86)
LIGHTING_SRV(Texture2D<float4>, TexLandRMAOS2Sampler, 87)
LIGHTING_SRV(Texture2D<float4>, TexLandRMAOS3Sampler, 88)
LIGHTING_SRV(Texture2D<float4>, TexLandRMAOS4Sampler, 89)
LIGHTING_SRV(Texture2D<float4>, TexLandRMAOS5Sampler, 90)
LIGHTING_SRV(Texture2D<float4>, TexLandRMAOS6Sampler, 91)

#	endif

#else

LIGHTING_SRV(Texture2D<float4>, TexColorSampler, 0)
LIGHTING_SRV(Texture2D<float4>, TexNormalSampler, 1)  // normal in xyz, glossiness in w if not modelspacenormal

#	if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
LIGHTING_SRV(Texture2D<float4>, TexSpecularSampler, 2)
#	endif
#	if defined(FACEGEN)
LIGHTING_SRV(Texture2D<float4>, TexTintSampler, 3)
LIGHTING_SRV(Texture2D<float4>, TexDetailSampler, 4)
#	elif defined(PARALLAX)
LIGHTING_SRV(Texture2D<float4>, TexParallaxSampler, 3)
#	elif defined(PROJECTED_UV) && !defined(SPARKLE)
LIGHTING_SRV(Texture2D<float4>, TexProjDiffuseSampler, 3)
#	endif

#	if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
LIGHTING_SRV(TextureCube<float4>, TexEnvSampler, 4)
LIGHTING_SRV(Texture2D<float4>, TexEnvMaskSampler, 5)
#	endif

#	if defined(TRUE_PBR) && !defined(FACEGEN)
LIGHTING_SRV(Texture2D<float4>, TexParallaxSampler, 4)
#	endif
#	if defined(TRUE_PBR)
LIGHTING_SRV(Texture2D<float4>, TexRMAOSSampler, 5)
#	endif

LIGHTING_SRV(Texture2D<float4>, TexGlowSampler, 6)

#	if defined(PROJECTED_MLP)
LIGHTING_SRV(Texture2D<float4>, TexLayerSampler, 7)
LIGHTING_SRV(Texture2D<float4>, TexProjNormalSampler, 8)
#	elif defined(MULTI_LAYER_PARALLAX)
LIGHTING_SRV(Texture2D<float4>, TexLayerSampler, 8)
#	elif defined(PROJECTED_UV) && !defined(SPARKLE)
LIGHTING_SRV(Texture2D<float4>, TexProjNormalSampler, 8)
#	endif

LIGHTING_SRV(Texture2D<float4>, TexBackLightSampler, 9)

#	if defined(PROJECTED_UV)
LIGHTING_SRV(Texture2D<float4>, TexProjDetail, 10)
#	endif

LIGHTING_SRV(Texture2D<float4>, TexCharacterLightProjNoiseSampler, 11)
LIGHTING_SRV(Texture2D<float4>, TexRimSoftLightWorldMapOverlaySampler, 12)

#	if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
LIGHTING_SRV(Texture2D<float4>, TexWorldMapOverlaySnowSampler, 13)
#	endif

#endif

#if defined(LODLANDNOISE)
LIGHTING_SRV(Texture2D<float4>, TexLandLodNoiseSampler, 15)
#endif

LIGHTING_SRV(Texture2D<float4>, TexShadowMaskSampler, 14)

#if defined(SKIN) && defined(CS_SKIN)
static Texture2D<float4> TexSkinExtraSampler = ResourceDescriptorHeap[LightingDraw.SkinResources.x];
static Texture2D<float4> TexSkinWetnessSampler = ResourceDescriptorHeap[LightingDraw.SkinResources.y];
#endif

#endif
