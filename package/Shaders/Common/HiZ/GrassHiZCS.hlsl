// Dual-target (Common/OrgResources.hlsli).
#include "Common/OrgResources.hlsli"

// Reduce 4x4 blocks to farthest depth (0 near, 1 far).
struct HiZParameters
{
	uint2 SrcSize;
	uint2 DstSize;
#if !defined(CS_ORG_BINDLESS)
	float2 InvTexSize;
	uint UseTerrainDepth;
	uint _pad;
#endif
};

#define HIZ_RESOURCES(X)                       \
	X(SRV, Texture2D<unorm float>, SrcDepth, 0) \
	X(UAV, RWTexture2D<float>, HiZ, 0)          \
	X(LATCH, HiZParameters, HiZParams, 0)
ORG_PUSH_BLOCK(HIZ_RESOURCES(ORG_HANDLE))
HIZ_RESOURCES(ORG_RESOURCE)

// Must match kPyramidFactor in ORGViewAtmosphereVolume.cpp.
#define HIZ_DOWNSAMPLE_FACTOR 4

#if defined(CS_ORG_BINDLESS)
float LoadMinDepth(int2 pixel)
{
	return SrcDepth.Load(int3(pixel, 0));
}
#else
// Grass Optimizations' pyramid, over the live depth: Terrain Blending keeps the terrain's in a texture of its own.
Texture2D<unorm float> TerrainDepth : register(t1);
SamplerState PointClampSampler : register(s0);

float4 GatherMinDepth(float2 uv)
{
	float4 depth = SrcDepth.GatherRed(PointClampSampler, uv);
	[branch] if (HiZParams.UseTerrainDepth)
		depth = min(depth, TerrainDepth.GatherRed(PointClampSampler, uv));

	return depth;
}

float LoadMinDepth(int2 pixel)
{
	float depth = SrcDepth.Load(int3(pixel, 0));
	[branch] if (HiZParams.UseTerrainDepth)
		depth = min(depth, TerrainDepth.Load(int3(pixel, 0)));

	return depth;
}
#endif

[numthreads(8, 8, 1)] void main(uint3 tid : SV_DispatchThreadID) {
	if (any(tid.xy >= HiZParams.DstSize))
		return;

	const int2 sourceOrigin = int2(tid.xy) * HIZ_DOWNSAMPLE_FACTOR;
	float maxDepth = 0.0;

#if !defined(CS_ORG_BINDLESS)
	[branch] if (all(sourceOrigin + (HIZ_DOWNSAMPLE_FACTOR - 1) < int2(HiZParams.SrcSize)))
	{
		const float2 base = float2(sourceOrigin);
		const float4 q00 = GatherMinDepth((base + float2(1.0, 1.0)) * HiZParams.InvTexSize);
		const float4 q20 = GatherMinDepth((base + float2(3.0, 1.0)) * HiZParams.InvTexSize);
		const float4 q02 = GatherMinDepth((base + float2(1.0, 3.0)) * HiZParams.InvTexSize);
		const float4 q22 = GatherMinDepth((base + float2(3.0, 3.0)) * HiZParams.InvTexSize);

		const float4 q = max(max(q00, q20), max(q02, q22));
		maxDepth = max(max(q.x, q.y), max(q.z, q.w));
	}
	else
#endif
	{
		// Far-depth padding keeps partial tiles from occluding visible geometry.
		[unroll] for (int y = 0; y < HIZ_DOWNSAMPLE_FACTOR; ++y)
		{
			[unroll] for (int x = 0; x < HIZ_DOWNSAMPLE_FACTOR; ++x)
			{
				const int2 sourcePixel = sourceOrigin + int2(x, y);
				maxDepth = max(maxDepth, all(sourcePixel < int2(HiZParams.SrcSize)) ? LoadMinDepth(sourcePixel) : 1.0);
			}
		}
	}

	HiZ[tid.xy] = maxDepth;
}
