#ifndef COMPUTESHADER
#	define COMPUTESHADER
#endif
#define PS_LINEAR_SHADOW_SAMPLER

// Dual-target (Common/OrgResources.hlsli). On the render graph every handle this program reads, its own and its headers',
// comes from one table (ViewAtmosphere/MediumTableList.hlsli), written by ORGViewAtmosphereVolume. The push block holds
// the shared constants, the table, the engine local shadows' latch, the farthest depth's size, the
// grid the dispatch works on, the medium's parameters and the sun's shadow light. Under D3D11 every declaration is the register it
// was, so FXC output is unchanged.
#define ORG_SHARED_CONSTANTS
#define ORG_HEADER_RESOURCES
#define VIEW_ATMOSPHERE_ORG_HANDLES
#define VIEW_ATMOSPHERE_CONSTANT_DATA
#define PS_CLOUD_TRANSPORT_EXTERN
#include "Common/OrgResources.hlsli"
#include "ViewAtmosphere/MediumTableList.hlsli"

#if defined(CS_ORG_BINDLESS)
#	define VIEW_ATMOSPHERE_TABLE_FIELD(N) uint OrgHandle_##N;
struct ViewAtmosphereInjectTable
{
	VIEW_ATMOSPHERE_INJECT_TABLE(VIEW_ATMOSPHERE_TABLE_FIELD)
};
#	undef VIEW_ATMOSPHERE_TABLE_FIELD
// The engine local shadows are 4 LightLimitFix::LocalShadowData (448 bytes), read by offset.
struct ViewAtmosphereEngineShadows
{
	float4 Rows[28];
};
// Written by ORGViewAtmosphereVolume (FarthestDepthSize).
struct ViewAtmosphereDepthPyramid
{
	uint Mips;
	uint Padding;
	float2 Size;
};
#endif
#define VIEW_ATMOSPHERE_INJECT_PUSH(X)                                 \
	X(SHARED, ConstantBuffer, Shared, 0)                               \
	X(LATCH, ViewAtmosphereInjectTable, MediumTable, 0)                \
	X(EXTERN_LATCH, ViewAtmosphereEngineShadows, EngineLocalShadow, 1) \
	X(LATCH, ViewAtmosphereDepthPyramid, DepthPyramid, 2)              \
	X(PUSH, uint, MediumLevel, 0)                                      \
	X(EXTERN, Parameters, ViewAtmosphereConstants, 0)                  \
	X(EXTERN, DirectionalShadowLightData, MediumShadowLight, 98)
ORG_PUSH_BLOCK(VIEW_ATMOSPHERE_INJECT_PUSH(ORG_HANDLE))
#if defined(CS_ORG_BINDLESS)
ORG_RESOURCE(LATCH, ViewAtmosphereInjectTable, MediumTable, 0)
ORG_RESOURCE(LATCH, ViewAtmosphereDepthPyramid, DepthPyramid, 2)
#	define VIEW_ATMOSPHERE_TABLE_STATIC(N) static uint OrgHandle_##N = MediumTable.OrgHandle_##N;
VIEW_ATMOSPHERE_INJECT_TABLE(VIEW_ATMOSPHERE_TABLE_STATIC)
#	undef VIEW_ATMOSPHERE_TABLE_STATIC
// Declared by the headers, never read here.
ORG_RESOURCE(UNREAD, Texture3D<float4>, ViewAtmosphereLuminance, 125)
ORG_RESOURCE(UNREAD, Texture3D<float4>, ViewAtmosphereTransmittance, 126)
ORG_RESOURCE(UNREAD, Texture2D<float4>, DepthTexture, 17)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexSvLut, 62)
ORG_RESOURCE(UNREAD, Texture3D<float4>, TexApLut, 63)
ORG_RESOURCE(UNREAD, Texture2D<unorm float>, TexApShadow, 64)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexSkyTail, 66)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexVolCubeDepth, 67)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexLightningReflection, 109)
ORG_RESOURCE(UNREAD, Texture2D<float>, TexVolTr, 110)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexVolLum, 111)
ORG_RESOURCE(UNREAD, Texture2D<float4>, TexLightningChannels, 113)
ORG_RESOURCE(UNREAD, TextureCube<float>, TexVolCubeTr, 114)
ORG_RESOURCE(UNREAD, TextureCube<float4>, TexVolCubeLum, 115)
ORG_RESOURCE(UNREAD, TextureCube<float>, CloudSelfShadowTexture, 26)
ORG_RESOURCE(UNREAD_LATCH, StrictLightDataValues, StrictLightData, 3)
static uint FarthestDepthMips = DepthPyramid.Mips;
static float2 FarthestDepthSize = DepthPyramid.Size;
#endif

#include "Common/Random.hlsli"
#include "Common/ViewAtmosphere.hlsli"
#include "PhysicalSky/Common.hlsli"

ORG_HEADER_SAMPLER(SamplerState, LinearSampler, 0)
ORG_HEADER_SAMPLER(SamplerComparisonState, ShadowSampler, 1)
ORG_HEADER_SRV(Texture3D<float4>, MediumHistory, 0)
ORG_HEADER_SRV(Texture2DArray<float4>, DirectionalShadowMap, 1)
ORG_HEADER_SRV(Texture2D<float4>, MediumMsLut, 2)
ORG_HEADER_SRV(Texture2D<float>, FarthestDepth, 4)
ORG_HEADER_UAV(RWTexture3D<float4>, MediumSource, 0)
#if !defined(CS_ORG_BINDLESS)
cbuffer MediumDispatch : register(b0)
{
	uint MediumLevel;
	uint FarthestDepthMips;  // 0 updates every cell each frame
	float2 FarthestDepthSize;
};
#endif
#include "Common/DirectionalShadowLightData.hlsli"
#if defined(CS_ORG_BINDLESS)
ORG_RESOURCE(CBUFFER, DirectionalShadowLightData, MediumShadowLight, 98)
#	define MEDIUM_SHADOW_LIGHT ORG_CB(MediumShadowLight)
#else
StructuredBuffer<DirectionalShadowLightData> DirectionalShadowLights : register(t98);
#	define MEDIUM_SHADOW_LIGHT DirectionalShadowLights[0]
#endif

#if defined(TERRAIN_SHADOWS)
#	include "TerrainShadows/TerrainShadows.hlsli"
#endif

float MediumVisibility(float3 position, out float atmosphereVisibility, out float3 diffuseVisibility)
{
	float visibility = 1.0;
	if (VIEW_ATMOSPHERE_PARAMETERS.flags.z & 1u) {
		// Members, not a copy: DXC cannot copy this struct out of a constant buffer.
		const float depth = SharedData::GetScreenDepth(FrameBuffer::GetShadowDepth(position));
		if (MEDIUM_SHADOW_LIGHT.EndSplitDistances.y > 0.0 && depth < MEDIUM_SHADOW_LIGHT.EndSplitDistances.y) {
			const uint cascade = depth >= MEDIUM_SHADOW_LIGHT.EndSplitDistances.x ? 1u : 0u;
			const float3 posLS = mul(MEDIUM_SHADOW_LIGHT.ShadowProj[cascade], float4(position + FrameBuffer::CameraPosAdjust.xyz, 1)).xyz;
			if (all(posLS.xy >= 0.0) && all(posLS.xy <= 1.0)) {
				const float bias = SharedData::viewAtmosphereSettings.shadowBias;
				visibility *= dot(float4(DirectionalShadowMap.GatherRed(LinearSampler, float3(posLS.xy, cascade)) > posLS.z - bias), 0.25);
			}
		}
	}
#ifdef TERRAIN_SHADOWS
	if (VIEW_ATMOSPHERE_PARAMETERS.flags.z & 256u)
		visibility *= TerrainShadows::GetTerrainShadow(position + FrameBuffer::CameraPosAdjust.xyz, LinearSampler);
#endif
	atmosphereVisibility = visibility;
	float layerShadow = 1.0;
#ifdef CLOUD_SHADOWS
	if ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 512u) && CloudShadows::IntersectCloudDist(position, SharedData::DirLightDirection.xyz) >= 0.0)
		layerShadow = CloudShadows::GetCloudShadowMult(position, LinearSampler);
#endif
	const float volumeShadow = PhysSky::SampleCloudTransmittance(position + FrameBuffer::CameraPosAdjust.xyz, LinearSampler, true).x;
	const float2 remap = SharedData::physSkyData.cloudShadowRemapRange;
	// MS LUTs assume clear-sky illumination. Keep cloud transport on that source
	// beyond the direct-shadow box, including light scattered by the clouds.
	diffuseVisibility = atmosphereVisibility * PhysSky::Remap(layerShadow, remap.x, remap.y, 0, 1) * PhysSky::GetCloudDiffuseTransmittance(position + FrameBuffer::CameraPosAdjust.xyz);
	atmosphereVisibility *= PhysSky::Remap(layerShadow, remap.x, remap.y, 0, 1) * PhysSky::Remap(volumeShadow, remap.x, remap.y, 0, 1);
	visibility *= layerShadow * (SharedData::physSkyData.directionalLightEnabled ? volumeShadow : 1.0);
	return saturate(visibility);
}

#ifdef EXP_HEIGHT_FOG
#	define VIEW_ATMOSPHERE_INJECTION
#	include "ExponentialHeightFog/VolumetricFogCommon.hlsli"
#	include "IBL/IBL.hlsli"
ORG_HEADER_SRV(TextureCube<float3>, MediumEnvironment, 31)
#	define SKYLIGHTING_PROBE_REGISTER t50
#	include "Skylighting/Skylighting.hlsli"
#	ifdef LIGHT_LIMIT_FIX
#		include "LightLimitFix/LightLimitFix.hlsli"
ORG_HEADER_SRV(Texture2DArray<float>, EngineLocalShadowMaps, 5)
#		if defined(CS_ORG_BINDLESS)
static ByteAddressBuffer OrgLatch_EngineLocalShadow = ResourceDescriptorHeap[OrgHandle_EngineLocalShadow];
// One engine local shadow by index, read from the latch by offset, as the fog's scattering reads it. LocalShadowData is
// 112 bytes: a float4x4 and three float4.
LightLimitFix::LocalShadowData EngineLocalShadowAt(uint a_index)
{
	return OrgLatch_EngineLocalShadow.Load<LightLimitFix::LocalShadowData>(OrgOffset_EngineLocalShadow + 112 * a_index);
}
#			define VOLUMETRIC_FOG_ENGINE_LOCAL_SHADOW(i) EngineLocalShadowAt(i)
#		else
cbuffer EngineLocalShadowCB : register(b1)
{
	LightLimitFix::LocalShadowData EngineLocalShadows[4];
};
#		endif
#	endif
#	define VolumetricFogGridSize VIEW_ATMOSPHERE_PARAMETERS.grids[MediumLevel].size.xyz
#	define VolumetricFogInvGridSize (1.0 / VolumetricFogGridSize)
#	define VolumetricFogHasDirectionalShadowMap ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 1u) != 0u)
#	define VolumetricFogHasIBL ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 4u) != 0u)
#	define VolumetricFogHasSkylighting ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 8u) != 0u)
#	define VolumetricFogHasLocalLights ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 32u) != 0u)
#	define VolumetricFogHasLocalShadowCache ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 64u) != 0u)
#	define VolumetricFogHasEngineLocalShadows ((VIEW_ATMOSPHERE_PARAMETERS.flags.z & 128u) != 0u)
#	define VolumetricFogStateFrameIndexMod8 (SharedData::FrameCount & 7u)
namespace ExponentialHeightFog
{
	float3 ComputeCellWorldPosition(uint3 coord, float3 offset, out float viewDepth)
	{
		const float3 position = ViewAtmosphere::Position(VIEW_ATMOSPHERE_PARAMETERS.grids[MediumLevel], coord, offset);
		viewDepth = abs(mul(FrameBuffer::CameraView, float4(position, 1)).z);
		return position;
	}
}
#	define VOLUMETRIC_FOG_SHADOW_LIGHT MEDIUM_SHADOW_LIGHT
#	include "ExponentialHeightFog/VolumetricFogLighting.hlsli"

float4 AnalyticalFogSource(float3 position, float3 direction, float3 materialPosition, float visibility)
{
	const SharedData::ExponentialHeightFogSettings fog = SharedData::exponentialHeightFogSettings;
	if (length(materialPosition) < fog.startDistance)
		return 0.0;
	const float height = materialPosition.z + FrameBuffer::CameraPosAdjust.z;
	const float density = 0.001 * (fog.fogDensity * exp2(-fog.fogHeightFalloff * 0.001 * max(height - fog.fogHeight, 0.0)) +
									  fog.fogDensity2 * exp2(-fog.fogHeightFalloff2 * 0.001 * max(height - fog.fogHeight2, 0.0)));
	const float extinction = density * 0.48045301392;
	if (extinction <= 0.0)
		return 0.0;
	float3 color = fog.fogInscatteringColor.rgb * fog.fogInscatteringColor.a;
	const float3 cubeDirection = normalize(lerp(position, float3(0, 0, 1), saturate((fog.cubemapMipLevel + 1.0) / 9.0)));
	float3 environment = 0.0;
	if (!SharedData::InInterior && fog.useSkyIBL && VolumetricFogHasIBL)
		environment = ImageBasedLighting::GetSkyIBLColor(cubeDirection);
	if (SharedData::InInterior && fog.useDynamicCubemaps && (VIEW_ATMOSPHERE_PARAMETERS.flags.z & 1024u))
		environment = MediumEnvironment.SampleLevel(LinearSampler, cubeDirection, fog.cubemapMipLevel).rgb;
	color += environment * fog.inscatteringTint.rgb * fog.inscatteringTint.a;
	color += ComputeDirectionalLightColor(position) * ExponentialHeightFog::HenyeyGreenstein(dot(GetFogLightDirection(), direction), fog.directionalInscatteringAnisotropy) * fog.directionalInscatteringMultiplier * visibility;
	return float4(max(ColorManagement::SceneToLinear(color), 0.0) * extinction, extinction);
}
#endif

float3 AtmosphereLight(uint lightIndex, float3 position, float3 direction, float3 lightDir, float3 color, float3 rayleigh, float3 mie, float directVisibility, float3 diffuseVisibility)
{
	if (!any(color > 0.0) || dot(lightDir, lightDir) < 0.5 || !any(rayleigh + mie > 0.0))
		return 0.0;
	const float3 planet = PhysSky::GetMediumPlanetPosition(position);
	const float radius = length(planet);
	const float cosine = dot(direction, lightDir);
	const float3 tr = PhysSky::SampleAtmosphereLightTr(PhysSky::TexTrLut, LinearSampler, planet, lightDir, SharedData::physSkyData.diskAngularRadius[lightIndex]);
	const float3 ms = MediumMsLut.SampleLevel(LinearSampler, PhysSky::MsLutUv(radius, dot(planet / radius, lightDir)), 0).rgb;
	float fogTransmittance = 1.0;
#ifdef EXP_HEIGHT_FOG
	if (VIEW_ATMOSPHERE_PARAMETERS.flags.y != 0u)
		fogTransmittance = ExponentialHeightFog::EvaluateHeightFogLightTransmittance(position, FrameBuffer::CameraPosAdjust.xyz, lightDir);
#endif
	return color * (directVisibility * fogTransmittance * tr * (rayleigh * PhysSky::DiskRayleigh(cosine, lightIndex) + mie * PhysSky::SampleDiskPhase(cosine, lightIndex).z) + diffuseVisibility * (rayleigh + mie) * ms);
}

/** @brief Whether the cell, grown by margin cells sideways and towards the camera, is behind the farthest opaque depth. */
bool IsCellHidden(ViewAtmosphere::Grid grid, uint3 coord, uint margin)
{
	[branch] if (coord.z < margin) return false;
	const float2 footprintMin = saturate((float2(coord.xy) - margin) / grid.size.xy) * FarthestDepthSize;
	const float2 footprintMax = saturate((float2(coord.xy) + 1.0 + margin) / grid.size.xy) * FarthestDepthSize;
	const float2 footprint = footprintMax - footprintMin;
	// This mip covers the footprint with at most 2x2 texels.
	const uint mip = uint(ceil(log2(max(max(footprint.x, footprint.y), 1.0))));
	[branch] if (mip >= FarthestDepthMips) return false;
	const int2 lastTexel = max(int2(ceil(FarthestDepthSize / float(1u << mip))) - 1, 0);
	const int2 lo = min(int2(footprintMin) >> mip, lastTexel);
	const int2 hi = min(int2(footprintMax) >> mip, lastTexel);
	const float farthest = max(max(FarthestDepth.Load(int3(lo, mip)), FarthestDepth.Load(int3(hi.x, lo.y, mip))),
		max(FarthestDepth.Load(int3(lo.x, hi.y, mip)), FarthestDepth.Load(int3(hi, mip))));
	// Slices are radial, so the footprint corner farthest from the screen center has the least camera depth.
	const float2 outerCorner = lerp(-float(margin), 1.0 + margin, float2(coord.xy * 2u + 1u > grid.size.xy));
	const float3 nearest = ViewAtmosphere::Position(grid, uint3(coord.xy, coord.z - margin), float3(outerCorner, 0.0));
	return farthest < 1.0 && abs(mul(FrameBuffer::CameraView, float4(nearest, 1)).z) > SharedData::GetScreenDepth(farthest);
}

/** @brief Frames between lighting updates: 1 where visible surfaces can sample the cell, 2 beside those cells, 4 deeper behind geometry. */
uint GetUpdateInterval(ViewAtmosphere::Grid grid, uint3 coord)
{
	// Without mips no cell counts as hidden.
	[branch] if (!IsCellHidden(grid, coord, 1u)) return 1u;
	return IsCellHidden(grid, coord, 2u) ? 4u : 2u;
}

/** @brief Fetches last frame's source at the cell's world position; false when it has none. */
bool SampleHistory(ViewAtmosphere::Grid grid, float3 center, out float4 old)
{
	old = 0.0;
	const float3 previous = center + FrameBuffer::CameraPosAdjust.xyz - FrameBuffer::CameraPreviousPosAdjust.xyz;
	const float4 clip = mul(FrameBuffer::CameraPreviousViewProjUnjittered, float4(previous, 1));
	const float2 uv = clip.xy / max(clip.w, 1e-6) * float2(0.5, -0.5) + 0.5;
	const float previousDistance = length(previous);
	if (!(VIEW_ATMOSPHERE_PARAMETERS.history.x > 0.0 && SharedData::ResetHistory == 0u && clip.w > 0.0 && all(uv > 0.0) && all(uv < 1.0) && previousDistance >= grid.depth.x && previousDistance < grid.depth.y))
		return false;
	const float slice = ViewAtmosphere::SourceSlice(grid, previousDistance);
	const float3 historyUv = ViewAtmosphere::AtlasUv(grid, uv, clamp(slice, 0.0, float(grid.size.z - 1u)));
	old = MediumHistory.SampleLevel(LinearSampler, historyUv, 0);
	return all(isfinite(old));
}

[numthreads(8, 8, 4)] void main(uint3 coord : SV_DispatchThreadID, uint3 group : SV_GroupID) {
	const ViewAtmosphere::Grid grid = VIEW_ATMOSPHERE_PARAMETERS.grids[MediumLevel];
	if (any(coord >= grid.size.xyz))
		return;
	float4 old;
	const bool historyValid = SampleHistory(grid, ViewAtmosphere::Position(grid, coord, 0.5), old);
	const uint updateInterval = historyValid ? GetUpdateInterval(grid, coord) : 1u;
	// Staggered by thread group: a wave only saves time when all its cells wait.
	[branch] if (((group.x + 2u * group.y + group.z + SharedData::FrameCountAlwaysActive) & (updateInterval - 1u)) != 0u)
	{
		MediumSource[coord + grid.offset.xyz] = old;
		return;
	}
	const uint2 seed = Random::pcg2d(coord.xy + uint2(coord.z * 313u, MediumLevel * 997u));
	const float jitter = lerp(0.5, Random::R2Modified(SharedData::FrameCountAlwaysActive, seed / 4294967295.0).x, VIEW_ATMOSPHERE_PARAMETERS.history.y);
	const float2 xyJitter = Random::R2Modified(SharedData::FrameCountAlwaysActive, seed.yx / 4294967295.0) - 0.5;
	const float3 offset = float3(0.5 + xyJitter * VIEW_ATMOSPHERE_PARAMETERS.history.z, jitter);
	const float3 position = ViewAtmosphere::Position(grid, coord, offset);
	const float3 center = ViewAtmosphere::Position(grid, coord, 0.5);
	// From the cell's far end: the first cell starts at the camera, where a position has no direction.
	const float3 direction = normalize(ViewAtmosphere::Position(grid, coord, float3(offset.xy, 1.0)));
	float atmosphereVisibility;
	float3 diffuseVisibility;
	const float visibility = MediumVisibility(position, atmosphereVisibility, diffuseVisibility);
	const SharedData::PhysSkyData sky = SharedData::physSkyData;
	float3 rayleigh, mie, extinction;
	PhysSky::GetMediumCoefficients(position, rayleigh, mie, extinction);
	float3 light = 0.0;
	// A real loop: unrolled, the three copies of the light code need so many registers that fewer waves fit on the GPU.
	[loop] for (uint i = 0u; i < 3u; i++)
	{
		const float3 lightDir = i == 0u ? sky.sunDir : (i == 1u ? sky.masserDir : sky.secundaDir);
		const float3 color = i == 0u ? sky.sunlightColor : (i == 1u ? sky.masserColor : sky.secundaColor);
		light += AtmosphereLight(i, position, direction, lightDir, color, rayleigh, mie, atmosphereVisibility, diffuseVisibility);
	}
	light *= sky.apLumMix;
	float fogExtinction = 0.0;
#ifdef EXP_HEIGHT_FOG
	if (VIEW_ATMOSPHERE_PARAMETERS.flags.y != 0u) {
		float4 fog;
		if (SharedData::exponentialHeightFogSettings.volumetricFogEnabled) {
			fog = ComputeLightScattering(coord, offset, visibility, center, direction);
			const float fade = saturate((length(center) - SharedData::exponentialHeightFogSettings.volumetricFogStartDistance) /
										max(SharedData::exponentialHeightFogSettings.volumetricFogNearFadeInDistance, 1.0));
			fog *= fade;
		} else {
			fog = AnalyticalFogSource(position, direction, center, visibility);
		}
		fog *= 1000.0 / GAME_UNIT_TO_M;
		light += fog.rgb;
		fogExtinction = fog.a;
	}
#endif
	float4 source = float4(max(light, 0.0), max(fogExtinction, 0.0));
	if (historyValid) {
		const float extinctionChange = abs(old.a - source.a) / max(max(old.a, source.a), 1e-6);
		// The power keeps the response time in frames independent of the interval.
		const float historyWeight = pow(VIEW_ATMOSPHERE_PARAMETERS.history.x, updateInterval) * saturate(1.0 - extinctionChange * 4.0);
		source = lerp(source, old, historyWeight);
	}
	MediumSource[coord + grid.offset.xyz] = min(source, 65504.0);
}
