// Drawcall Limit Fix. The sun's attenuation and the skylighting of each visible grass instance.
//
// Both are taken at one point of the instance, so its pixels share them: the resolve (RunGrass.hlsl) reads them here instead of sampling
// the fog, clouds, shadows and probes per pixel. It runs right before the resolve, after the frame's probes and cloud shadows are made.
// The cull lists the visible instances. One past the list's room (kLitInstances) is lit by the resolve itself.
#ifndef COMPUTESHADER
#	define COMPUTESHADER
#endif
#define PHYSSKY_CACHED_DIRLIGHT_TR
#define ORG_SHARED_CONSTANTS
#define ORG_HEADER_RESOURCES
#include "Common/OrgResources.hlsli"

// Must match GrassLightingConstants (Features/Grass/GrassTables.h). The shared handles are the frame record's views, so the camera and the
// settings are the ones the resolve reads.
#define GRASS_LIGHTING_PUSH(X) X(SHARED, ConstantBuffer, Shared, 0)
cbuffer OrgBindings : register(b0)
{
	GRASS_LIGHTING_PUSH(ORG_HANDLE)
	uint2 RecordRef;  // the frame record (DCLFFrameRecord.hlsli)
	uint2 DrawRef;    // GrassInstances::DrawRow
	uint2 DrawsRef;   // GrassInstances::DrawsHeader
	uint LightIndex;  // RWByteAddressBuffer: the visible instances' slots, then their InstanceLight
	uint GrassLightingPadding;
}

#include "Common/DeviceRef.hlsli"

// The resolve's own textures, by its registers, from the frame record.
#define GRASS_FRAME_TEXTURE(N, R) static uint OrgHandle_##N = DeviceLoad(uint, DeviceRefAdd(RecordRef, 224 + 4 * R), 4);
GRASS_FRAME_TEXTURE(CloudShadowsTexture, 25)
GRASS_FRAME_TEXTURE(SkylightingProbeArray, 50)
GRASS_FRAME_TEXTURE(SkylightingProbeCoverage, 51)
GRASS_FRAME_TEXTURE(SkylightingZenithDepth, 52)
GRASS_FRAME_TEXTURE(ShadowVisibilityProbeArray, 53)
GRASS_FRAME_TEXTURE(TexDirLightTr, 54)
GRASS_FRAME_TEXTURE(ShadowHeightTexture, 60)
GRASS_FRAME_TEXTURE(MeanProfile, 69)
GRASS_FRAME_TEXTURE(TexShadowVolume, 112)
// Declared by the headers, never read here.
ORG_RESOURCE(UNREAD, Texture2D<float4>, DepthTexture, 17)
ORG_RESOURCE(UNREAD, Texture3D<float4>, ExponentialHeightFogIntegratedLightScattering, 19)
ORG_RESOURCE(UNREAD, Texture3D<float4>, ExponentialHeightFogIntegratedLightScatteringFar, 22)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexTrLut, 61)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexSvLut, 62)
ORG_RESOURCE(UNREAD, Texture3D<float4>, TexApLut, 63)
ORG_RESOURCE(UNREAD, Texture2D<unorm float>, TexApShadow, 64)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexSkyTail, 66)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexVolCubeDepth, 67)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexCloudDiffuseTransport, 70)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexDiskPhaseLut, 106)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexLightningReflection, 109)
ORG_RESOURCE(UNREAD, Texture2D<float>, TexVolTr, 110)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexVolLum, 111)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexLightningChannels, 113)
ORG_RESOURCE(UNREAD, TextureCube<float>, TexVolCubeTr, 114)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexVolCubeLum, 115)
ORG_RESOURCE(UNREAD, Texture3D<float4>, ViewAtmosphereLuminance, 125)
ORG_RESOURCE(UNREAD, Texture3D<float4>, ViewAtmosphereTransmittance, 126)
ORG_RESOURCE(UNREAD, StructuredBuffer<uint>, ViewAtmosphereData, 127)
ORG_RESOURCE(UNREAD_LATCH, DirectionalShadowLightData, DirectionalShadowLight, 98)

// GrassLayout.h.
static const uint kInstanceBytes = 32;
static const uint kShapeRowBytes = 32;
static const uint kBucketRowBytes = 224;
static const uint kFrameBytes = 12;
static const uint kFrameTierMask = 3;
static const uint kFrameSimpleShading = 8;
static const uint kLitInstances = 65536;
static const uint kInstanceLightBytes = 32;
static const uint kBucketColourSampler = 40, kBucketCanopyHeight = 200;
static const uint kPhaseOneInstances = 24;  // DrawsHeader: phase two's count follows
static const uint kRowWrapSampler = 224;    // DrawRow

DeviceRef GrassTable(uint a_offset) { return DeviceLoad(uint2, DeviceRefAdd(DrawRef, a_offset), 8); }

// The bucket's own sampler, as in the resolve.
static uint GrassSamplerIndex = 0;
SamplerState GrassSampler()
{
	SamplerState s = SamplerDescriptorHeap[NonUniformResourceIndex(GrassSamplerIndex)];
	return s;
}
SamplerState GrassWrapSampler()
{
	SamplerState s = SamplerDescriptorHeap[DeviceLoad(uint, DeviceRefAdd(DrawRef, kRowWrapSampler), 4)];
	return s;
}
#define LinearSampler GrassSampler()
#define SampColorSampler GrassSampler()

#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#if defined(SKYLIGHTING)
#	define SKYLIGHTING_PROBE_REGISTER t50
#	define SKYLIGHTING_COVERAGE_REGISTER t51
#	define SKYLIGHTING_ZENITH_REGISTER t52
#	define SKYLIGHTING_SHADOW_VIS
#	define SKYLIGHTING_LINEAR_WRAP_SAMPLER GrassWrapSampler()
#	include "Skylighting/Skylighting.hlsli"
#endif
#if defined(EXP_HEIGHT_FOG)
#	include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#endif
#if defined(PHYSICAL_SKY)
#	include "PhysicalSky/Common.hlsli"
#endif
#include "Common/ShadowSampling.hlsli"

#include "Common/GrassInstanceLighting.hlsli"

float2 Halfs(uint a_word) { return float2(f16tof32(a_word & 0xFFFFu), f16tof32(a_word >> 16)); }

[numthreads(64, 1, 1)] void main(uint3 a_thread : SV_DispatchThreadID)
{
	const uint2 counts = DeviceLoad(uint2, DeviceRefAdd(DrawsRef, kPhaseOneInstances), 4);
	if (a_thread.x >= min(counts.x + counts.y, kLitInstances))
		return;
	RWByteAddressBuffer light = ResourceDescriptorHeap[LightIndex];
	const uint index = light.Load(a_thread.x * 4);

	const DeviceRef shape = DeviceRefAdd(GrassTable(8), kShapeRowBytes * DeviceLoad(uint, DeviceRefAdd(GrassTable(32), 4 * index), 4));
	const uint4 origin = DeviceLoad(uint4, shape, 4);  // w: the bucket
	const uint flags = DeviceLoad(uint, DeviceRefAdd(GrassTable(40), kFrameBytes * index + 4), 4) >> 16;
	const DeviceRef bucket = DeviceRefAdd(GrassTable(16), kBucketRowBytes * origin.w);
	const DeviceRef instance = DeviceRefAdd(GrassTable(0), kInstanceBytes * index);
	const uint4 low = DeviceLoad(uint4, instance, 16);
	const uint4 high = DeviceLoad(uint4, DeviceRefAdd(instance, 16), 16);
	GrassSamplerIndex = DeviceLoad(uint, DeviceRefAdd(bucket, kBucketColourSampler), 4);

	const float canopyHeight = asfloat(DeviceLoad(uint, DeviceRefAdd(bucket, kBucketCanopyHeight + 4 * (flags & kFrameTierMask)), 4));
	const float3 up = float3(Halfs(low.w).x, Halfs(high.y));
	const float3 base = (asfloat(origin.xyz) - FrameBuffer::CameraPosAdjust.xyz) + float3(Halfs(low.x), Halfs(low.y).x);
	const float3 canopy = GrassInstance::GetCanopyMiddle(base, up, canopyHeight, Halfs(high.z).y);

	float shadowVisibility = 1.0;
	float4 skylighting = 0.0;
	const float3 sun = GrassInstance::GetSunAttenuation(canopy, FrameBuffer::CameraPosAdjust.xyz, LinearSampler);
#if defined(SKYLIGHTING)
	skylighting = GrassInstance::SampleSkylighting(canopy, normalize(up), shadowVisibility, (flags & kFrameSimpleShading) != 0);
#endif
	const uint at = kLitInstances * 4 + a_thread.x * kInstanceLightBytes;
	light.Store4(at, asuint(float4(sun, shadowVisibility)));
	light.Store4(at + 16, asuint(skylighting));
}
