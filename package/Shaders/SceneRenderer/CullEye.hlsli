#ifndef DCLF_CULL_EYE_HLSLI
#define DCLF_CULL_EYE_HLSLI

#include "SceneRenderer/BuildDrawsLatch.hlsli"

// Project a world position less this eye in one precise expression: folded into a matrix or reordered, large terms would cancel in float. w is
// the radius margin.
float4 LatchCullEye(ByteAddressBuffer a_latch, uint a_latchOffset)
{
	return asfloat(a_latch.Load4(a_latchOffset + kLatchCullEye));
}

float4x4 LatchViewProj(ByteAddressBuffer a_latch, uint a_latchOffset)
{
	return float4x4(asfloat(a_latch.Load4(a_latchOffset + kLatchViewProj)), asfloat(a_latch.Load4(a_latchOffset + kLatchViewProj + 16)),
		asfloat(a_latch.Load4(a_latchOffset + kLatchViewProj + 32)), asfloat(a_latch.Load4(a_latchOffset + kLatchViewProj + 48)));
}

// A sphere test. NoNearPlane drops the near plane as BuildDraws does.
bool LatchInView(ByteAddressBuffer a_latch, uint a_latchOffset, float4x4 a_viewProj, float3 a_centre, float a_radius)
{
	const uint cullFlags = a_latch.Load(a_latchOffset + kLatchCullFlags);
	const float4 r0 = a_viewProj[0], r1 = a_viewProj[1], r2 = a_viewProj[2], r3 = a_viewProj[3];
	const precise float3 centre = a_centre - LatchCullEye(a_latch, a_latchOffset).xyz;
	float4 planes[6] = { r3 + r0, r3 - r0, r3 + r1, r3 - r1, r2, r3 - r2 };
	[unroll] for (uint p = 0; p < 6; ++p)
	{
		if (p == 4 && (cullFlags & kCullNoNearPlane) != 0)
			continue;
		const float length = sqrt(dot(planes[p].xyz, planes[p].xyz));
		if (length <= 0.0f)
			continue;
		if ((dot(planes[p].xyz, centre) + planes[p].w) / length < -a_radius)
			return false;
	}
	return true;
}

// Only a positive radius grows, since the test culls a zero radius whatever the planes.
float PortalRadiusWithMargin(float a_radius, float a_margin)
{
	return a_radius > 0.0f ? a_radius + a_margin : a_radius;
}

#endif  // DCLF_CULL_EYE_HLSLI
