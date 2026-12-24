#ifndef EXTENDED_MATERIALS_HEIGHT_PYRAMID_HLSLI
#define EXTENDED_MATERIALS_HEIGHT_PYRAMID_HLSLI

// The cell grid a mesh's height trace steps through (ExtendedMaterialsHeightTrace.hlsli). A trace knows no more of the height
// texture than its full range, so every cell of every level has the bounds (0, 1).

namespace ExtendedMaterials
{
	/// Level 0 is 128x128 cells over the texture's UV square, and each further level halves that.
	static const uint PyramidBaseCells = 128;
	static const uint PyramidLevels = 8;

	/// Finest level whose cells hold every texel a fetch at `mip` can return, for a source of one texel per base cell.
	/// A bilinear sample at mip m reads top-mip texels up to 1.5 * 2^m texels away.
	inline uint PyramidMinLevel(float mip)
	{
		const float level = ceil(0.585 + max(mip, 0.0));  // log2(1.5) = 0.585
		return (uint)clamp(level, 0.0, (float)(PyramidLevels - 1));
	}

	/// Source texels per UV unit at `mip`, for a source of one texel per base cell.
	inline float PyramidTexelsPerUV(float mip)
	{
		return exp2(log2((float)PyramidBaseCells) - max(mip, 0.0));
	}

	/// Coarsest level a trace over `levels` bounds levels of `baseCells` level-0 cells per UV
	/// needs: the one where the whole ray spans about one cell.
	inline uint PyramidStartLevelOf(float2 rayUV, uint minLevel, uint baseCells, uint levels)
	{
		const float cells = max(abs(rayUV.x), abs(rayUV.y)) * baseCells;
		return (uint)clamp(ceil(log2(max(cells, 1.0))), (float)minLevel, (float)(levels - 1));
	}

	// ---- Soft shadow ray ----
	// A ray from the shaded height toward the light through the height field, after
	// Tatarchuk 2006 (horizon test), with a cone-traced penumbra (cf. Quilez's SDF soft
	// shadows). Heights are the march's normalized units; the ray rises one unit per unit of
	// `t`. A point occludes only where the height field is above the ray, so a cavity is
	// shadowed on the side away from the light, not wherever its rim is higher than its floor.

	// Penumbra cone: half-shadow width per unit of ray rise. Sharp at contact, softer with
	// distance from the occluder.
	static const float ParallaxShadowPenumbra = 0.35;
	// Cap on the footprint widening, in normalized height. The footprint grows with the mip, so a high cap would
	// soften distant shadows to nothing.
	static const float ParallaxShadowMaxFootprint = 0.1;

	struct ParallaxShadowRay
	{
		float2 uvPerRise;  // UV offset per unit of ray rise
		float riseMax;     // rise from the origin to the height field's global maximum
		float footprint;   // ray rise across one height texel at the sampled mip
	};

	/// Shadow ray toward tangent-space light L from height h0. uvPerHeight is the march's UV
	/// offset per normalized height unit (its maxHeight); hMax the height field's maximum.
	inline ParallaxShadowRay MakeParallaxShadowRay(float3 L, float uvPerHeight, float h0, float hMax, float texelUV)
	{
		ParallaxShadowRay ray;
		// Same slope compression as the POM view ray, so the shadowed height field is the
		// displaced one, and grazing light stays bounded.
		ray.uvPerRise = L.xy * rcp(saturate(L.z) * 0.7 + 0.3) * uvPerHeight;
		ray.riseMax = max(hMax - h0, 0.0);
		// A texel's height is known only as an average over the texel, so an occluder edge is
		// placed to within one texel. Mapped to ray rise that widens the penumbra: distant
		// surfaces get soft, stable shadows instead of hard blobs of averaged height.
		ray.footprint = min(texelUV * rcp(max(length(ray.uvPerRise), 1e-6)), ParallaxShadowMaxFootprint);
		return ray;
	}

	/// Fraction of the light cone that clears height h sampled at rise t above h0.
	inline float ParallaxShadowTapVisibility(ParallaxShadowRay ray, float h0, float t, float h)
	{
		const float clearance = h0 + t - h;
		return saturate((clearance + ray.footprint) * rcp(t * ParallaxShadowPenumbra + ray.footprint + 1e-5));
	}

	inline float ParallaxShadowFinish(float visibility)
	{
		return visibility * visibility * (3.0 - 2.0 * visibility);
	}

	/// Distance along a ray from `uv` (in cells of level `n` per UV) to the cell boundary, per
	/// unit of ray parameter, for a ray moving `cellsPerParam` cells per unit.
	inline float PyramidCellExit(float2 uv, float n, float2 cellsPerParam)
	{
		const float2 p = frac(uv) * n;
		const float2 cell = floor(p);
		const float2 dist = float2(cellsPerParam.x > 0.0 ? cell.x + 1.0 - p.x : p.x - cell.x,
			cellsPerParam.y > 0.0 ? cell.y + 1.0 - p.y : p.y - cell.y);
		// An axis the ray does not move along never exits: on a boundary its dist is 0 and would stall the trace.
		const float2 param = abs(cellsPerParam) > 1e-7 ? dist * rcp(abs(cellsPerParam)) : 1e30;
		return min(param.x, param.y);
	}

	/// Ray-parameter step past a cell boundary: 1% of a cell.
	inline float PyramidCellNudge(float2 cellsPerParam)
	{
		return 0.01 * rcp(max(max(abs(cellsPerParam.x), abs(cellsPerParam.y)), 0.01));
	}
}

#endif  // EXTENDED_MATERIALS_HEIGHT_PYRAMID_HLSLI
