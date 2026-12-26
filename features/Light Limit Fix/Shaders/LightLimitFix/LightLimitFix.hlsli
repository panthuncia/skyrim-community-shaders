#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"

#include "Common/DCLFObjects.hlsli"
#include "Common/Game.hlsli"
#include "Common/NamespacedCBuffer.hlsli"
#include "Common/OrgResources.hlsli"
#include "LightLimitFix/Attenuation.hlsli"

namespace LightLimitFix
{

#include "LightLimitFix/Common.hlsli"

#if defined(CS_ORG_BINDLESS) && defined(ORG_HEADER_RESOURCES)
	// An ORG pass shader (ORG_HEADER_RESOURCES): the draw's strict lights are a latch region, an EXTERN_LATCH entry of the
	// shader's resource list (Common/OrgResources.hlsli), with the cbuffer's layout. The names below read it.
	struct StrictLightDataValues
	{
		uint NumStrictLights;
		int RoomIndex;
		uint ShadowBitMask;
		uint FirstPerson;
		float4 WorldEyePosition;
		Light StrictLights[15];
	};
	ORG_RESOURCE(LATCH, StrictLightDataValues, StrictLightData, 3)
	static const uint NumStrictLights = StrictLightData.NumStrictLights;
	static const int RoomIndex = StrictLightData.RoomIndex;
	static const uint ShadowBitMask = StrictLightData.ShadowBitMask;
	static const uint FirstPerson = StrictLightData.FirstPerson;
	static const float4 WorldEyePosition = StrictLightData.WorldEyePosition;
	static const Light StrictLights[15] = StrictLightData.StrictLights;
	int RoomIndexOf() { return RoomIndex; }
	uint ShadowBitMaskOf() { return ShadowBitMask; }
#else
	cbuffer StrictLightData : register(b3)
	{
		uint NSCB(LightLimitFix, NumStrictLights);
		int NSCB(LightLimitFix, RoomIndex);
		uint NSCB(LightLimitFix, ShadowBitMask);
		uint NSCB(LightLimitFix, FirstPerson);
		float4 NSCB(LightLimitFix, WorldEyePosition);
		Light NSCB(LightLimitFix, StrictLights)[15];
	};
	NSCB_ALIAS(LightLimitFix, uint, NumStrictLights)
#	if defined(DCLF_BINDLESS_DRAW)
	// Drawcall Limit Fix supplies these two per object from its own record, so that the StrictLightData
	// buffer stops being what makes a draw's binding record unique - DCLF writes nothing else into it, and
	// with NumStrictLights at 0 the StrictLights tail is never read. The cbuffer above keeps its
	// declaration and its layout: only the names change source, and NSCB_ALIAS is already exactly this
	// shape of static under DXC. Every other includer of this header compiles the aliases unchanged.
	// Read where used, not as statics: a plain draw's object word (DCLF_PULLED) is its sequence's, which its main loads after the
	// statics are initialised.
	int RoomIndexOf() { return DCLFObjects[DCLFObjectIndex].RoomIndex; }
	// The shadow lights are the draw's, selected by BuildDrawsCS this frame (the object word), not the record's; as the host shader
	// narrows them (Lighting.hlsl: none for a pass without DefShadow).
#		if defined(DCLF_SHADOW_LIGHT_MASK)
	uint ShadowBitMaskOf() { return DCLF_SHADOW_LIGHT_MASK; }
#		else
	uint ShadowBitMaskOf() { return DCLFLocalShadowMask; }
#		endif
#	else
	NSCB_ALIAS(LightLimitFix, int, RoomIndex)
	NSCB_ALIAS(LightLimitFix, uint, ShadowBitMask)
	int RoomIndexOf() { return RoomIndex; }
	uint ShadowBitMaskOf() { return ShadowBitMask; }
#	endif  // DCLF_BINDLESS_DRAW
	NSCB_ALIAS(LightLimitFix, uint, FirstPerson)
	NSCB_ALIAS(LightLimitFix, float4, WorldEyePosition)
	NSCB_ARRAY_ALIAS(LightLimitFix, Light, StrictLights, 15)
#endif      // CS_ORG_BINDLESS && ORG_HEADER_RESOURCES

	ORG_HEADER_SRV(StructuredBuffer<Light>, lights, 35)
	ORG_HEADER_SRV(StructuredBuffer<uint>, lightList, 36)       //MAX_CLUSTER_LIGHTS * 16^3
	ORG_HEADER_SRV(StructuredBuffer<LightGrid>, lightGrid, 37)  //16^3

#include "LightLimitFix/LocalShadowProjection.hlsli"

	ORG_HEADER_SRV(StructuredBuffer<LocalShadowData>, LocalShadows, 102)
	ORG_HEADER_SRV(Texture2DArray<float>, LocalShadowMaps, 103)

	bool GetClusterIndex(in float2 uv, in float z, inout uint clusterIndex)
	{
		const uint3 clusterSize = SharedData::lightLimitFixSettings.ClusterSize.xyz;

		if (!FrameBuffer::FrameParams.y)  // Fix first person lights
			uv = 0.5;

		z = max(z, SharedData::CameraData.y);

		uint clusterZ = log(z / SharedData::CameraData.y) * clusterSize.z / log(SharedData::CameraData.x / SharedData::CameraData.y);
		uint3 cluster = uint3(uint2(uv * clusterSize.xy), clusterZ);

		// Bounds validation to prevent out-of-range cluster indices
		if (any(cluster >= clusterSize))
			return false;

		clusterIndex = cluster.x + (clusterSize.x * cluster.y) + (clusterSize.x * clusterSize.y * cluster.z);
		return true;
	}

	static const uint ROOM_FLAG_COUNT = 128;  // Bits in Light::roomFlags

	bool IsLightIgnored(Light light)
	{
		if (light.lightFlags & LightLimitFix::LightFlags::Shadow) {
			return !(ShadowBitMaskOf() & (1 << light.shadowLightIndex));
		}

		// The unsigned compare also rejects -1, which means no room
		const int roomIndex = RoomIndexOf();
		if (!(light.lightFlags & LightFlags::PortalStrict) || (uint)roomIndex >= ROOM_FLAG_COUNT)
			return false;

		// Index the word directly: NVIDIA drivers miscompile an unrolled loop here in unoptimized shaders
		return !(light.roomFlags[(uint)roomIndex >> 5] & (1u << (roomIndex & 31)));
	}

	float2x2 GetShadowRotationMatrix(float noise)
	{
		float angle = noise * Math::TAU;
		float sinAngle, cosAngle;
		sincos(angle, sinAngle, cosAngle);
		return float2x2(cosAngle, sinAngle, -sinAngle, cosAngle);
	}

	/** @brief Bilinear PCF tap equivalent to SampleCmpLevelZero; the host shaders have no comparison sampler bound, so this uses Gather. */
	float SampleLocalShadowTap(Texture2DArray<float> shadowMaps, SamplerState samp, uint slice, float2 uv, float receiverDepth, float texel)
	{
		float2 texelPosition = uv / texel - 0.5;
		float2 weight = frac(texelPosition);
		float4 lit = float4(shadowMaps.GatherRed(samp, float3((floor(texelPosition) + 1.0) * texel, slice)) >= receiverDepth);
		return lerp(lerp(lit.w, lit.z, weight.x), lerp(lit.x, lit.y, weight.x), weight.y);
	}

	// A paraboloid half maps its hemisphere inside the unit disc of q = 2 * uv - 1 (per half when
	// omni stacks two halves vertically). Outside the disc the map holds no depth and reads as lit,
	// so PCF taps that fall past the rim are pulled back onto it.
	float2 ClampToParaboloidRim(float2 uv, bool omni, bool lowerHalf, float rimRadius)
	{
		float2 q = float2(2.0 * uv.x - 1.0, omni ? (lowerHalf ? 3.0 - 4.0 * uv.y : 4.0 * uv.y - 1.0) : 2.0 * uv.y - 1.0);
		float q2 = dot(q, q);
		float2 clamped = uv;
		[branch] if (q2 > rimRadius * rimRadius)
		{
			q *= rimRadius * rsqrt(q2);
			clamped = float2(q.x * 0.5 + 0.5, omni ? (lowerHalf ? 3.0 - q.y : q.y + 1.0) * 0.25 : q.y * 0.5 + 0.5);
		}
		return clamped;
	}

	float SampleLocalShadowPCF(Texture2DArray<float> shadowMaps, SamplerState samp, uint slice, float2 uv, float receiverDepth, float noise, float2 clampMin, float2 clampMax, float texel, uint sampleCount, float radiusUV,
		bool paraboloid = false, bool omni = false, bool lowerHalf = false)
	{
		float shadow = 0.0;
		// One texel inside the rim; omni halves are half as tall, so a texel spans twice as much of q.y
		const float rimRadius = 1.0 - (omni ? 4.0 : 2.0) * texel;
		[branch] if (sampleCount <= 1)
		{
			float2 tapUV = paraboloid ? ClampToParaboloidRim(uv, omni, lowerHalf, rimRadius) : uv;
			shadow = SampleLocalShadowTap(shadowMaps, samp, slice, clamp(tapUV, clampMin, clampMax), receiverDepth, texel);
		}
		else
		{
			const float2x2 rotationMatrix = GetShadowRotationMatrix(noise);
			const uint stride = sampleCount >= 8 ? 1 : 2;
			float sum = 0.0;
			// Unrolled, so that each tap's offset is a constant. Indexing the table costs more than the longer code.
			[unroll] for (uint i = 0; i < 8; ++i)
			{
				[branch] if (stride == 2 && (i & 1) != 0) continue;
				float2 tapUV = uv + mul(Random::SpiralSampleOffset8(i), rotationMatrix) * radiusUV;
				if (paraboloid)
					tapUV = ClampToParaboloidRim(tapUV, omni, lowerHalf, rimRadius);
				sum += SampleLocalShadowTap(shadowMaps, samp, slice, clamp(tapUV, clampMin, clampMax), receiverDepth, texel);
			}
			shadow = sum * (stride == 1 ? 0.125 : 0.25);
		}
		return shadow;
	}

	float SampleLocalShadow(Texture2DArray<float> shadowMaps, SamplerState samp, uint slice, float4 positionLS, float4 params, float coneExponent, float noise, float texel, uint sampleCount, float radiusUV, float backHalfShadow)
	{
		const LocalShadowLookup lookup = GetLocalShadowLookup(positionLS, params, coneExponent, texel);
		// An unsampled hemisphere position is behind the light.
		const float unsampled = (uint)params.x == LOCAL_SHADOW_TYPE_HEMISPHERE ? backHalfShadow : lookup.unsampled;
		return lookup.sampled ? SampleLocalShadowPCF(shadowMaps, samp, slice, lookup.uv, lookup.receiverDepth, noise, lookup.clampMin, lookup.clampMax, texel,
									sampleCount, radiusUV, lookup.paraboloid, lookup.omni, lookup.lowerHalf) *
		                            lookup.scale :
		                        unsampled;
	}

	// position is relative to eyePosition; each cached projection is relative to its own Origin.
	// Shadow behind a hemisphere light; Skyrim's vanilla mask leaves it lit.
	float GetLocalShadow(Texture2DArray<float> shadowMaps, SamplerState samp, LocalShadowData data, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float texel, uint sampleCount, float radiusUV, float backHalfShadow = 1.0)
	{
		float rawShadow = 1.0;
		float fade = 0.0;

		[branch] if (data.Params.y > 0.0)
		{
			fade = data.Params.w;
			const float3 shadowPosition = position + (eyePosition - data.Origin.xyz) + towardLight * (skinnedReceiver ? data.Params2.y : 0.0);
			rawShadow = SampleLocalShadow(shadowMaps, samp, slice, mul(data.ShadowProj, float4(shadowPosition, 1.0)), data.Params, data.Params2.x, noise, texel, sampleCount, radiusUV, backHalfShadow);
		}

		return lerp(1.0, rawShadow, fade);
	}

	// The cached shadow of a slot. A light loop has little room in registers, so this reads the record piece by piece instead of
	// holding its 28 values at once.
	float GetLocalShadow(SamplerState samp, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float backHalfShadow = 1.0)
	{
		float rawShadow = 1.0;
		float fade = 0.0;
		const float4 params = LocalShadows[slice].Params;

		[branch] if (params.y > 0.0)
		{
			fade = params.w;
			const float2 params2 = LocalShadows[slice].Params2.xy;
			const float3 shadowPosition = position + (eyePosition - LocalShadows[slice].Origin.xyz) + towardLight * (skinnedReceiver ? params2.y : 0.0);
			float4 positionLS = LocalShadows[slice].ShadowProj._m00_m10_m20_m30 * shadowPosition.x;
			positionLS = LocalShadows[slice].ShadowProj._m01_m11_m21_m31 * shadowPosition.y + positionLS;
			positionLS = LocalShadows[slice].ShadowProj._m02_m12_m22_m32 * shadowPosition.z + positionLS;
			positionLS += LocalShadows[slice].ShadowProj._m03_m13_m23_m33;
			rawShadow = SampleLocalShadow(LocalShadowMaps, samp, slice, positionLS, params, params2.x, noise,
				SharedData::lightLimitFixSettings.LocalShadowTexelSize, SharedData::lightLimitFixSettings.LocalShadowSamples, SharedData::lightLimitFixSettings.LocalShadowFilterRadius, backHalfShadow);
		}

		return lerp(1.0, rawShadow, fade);
	}

	// For receivers that skip a caster until it is cached: fades in the whole light, not just its shadow.
	float GetLocalShadowWithLightFade(SamplerState samp, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float backHalfShadow = 1.0)
	{
		LocalShadowData data = LocalShadows[slice];
		const float fadeIn = data.Params.w;
		data.Params.w = 1.0;
		return fadeIn * GetLocalShadow(LocalShadowMaps, samp, data, slice, position, eyePosition, towardLight, skinnedReceiver, noise,
							SharedData::lightLimitFixSettings.LocalShadowTexelSize, SharedData::lightLimitFixSettings.LocalShadowSamples, SharedData::lightLimitFixSettings.LocalShadowFilterRadius, backHalfShadow);
	}
}
