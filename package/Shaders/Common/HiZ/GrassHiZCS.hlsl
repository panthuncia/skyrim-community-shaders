// Dual-target (Common/OrgResources.hlsli).
#include "Common/OrgResources.hlsli"

// Reduce 4x4 blocks to farthest depth (0 near, 1 far).
struct HiZParameters
{
	uint2 SrcSize;
	uint2 DstSize;
};

#define HIZ_RESOURCES(X)                       \
	X(SRV, Texture2D<unorm float>, SrcDepth, 0) \
	X(UAV, RWTexture2D<float>, HiZ, 0)          \
	X(LATCH, HiZParameters, HiZParams, 0)
ORG_PUSH_BLOCK(HIZ_RESOURCES(ORG_HANDLE))
HIZ_RESOURCES(ORG_RESOURCE)

// Must match kPyramidFactor in ORGViewAtmosphereVolume.cpp.
#define HIZ_DOWNSAMPLE_FACTOR 4

float LoadMinDepth(int2 pixel)
{
	return SrcDepth.Load(int3(pixel, 0));
}

[numthreads(8, 8, 1)] void main(uint3 tid : SV_DispatchThreadID) {
	if (any(tid.xy >= HiZParams.DstSize))
		return;

	const int2 sourceOrigin = int2(tid.xy) * HIZ_DOWNSAMPLE_FACTOR;
	float maxDepth = 0.0;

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
