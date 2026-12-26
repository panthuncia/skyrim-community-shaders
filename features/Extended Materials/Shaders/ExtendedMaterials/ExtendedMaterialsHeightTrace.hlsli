// Shadow trace through a height field in levels of cells (ExtendedMaterialsHeightPyramid.hlsli),
// shared by every parallax source. Included once per source (no include guard), inside namespace
// ExtendedMaterials, with:
//   EM_TRACE_SUFFIX            appended to the function name (TraceParallaxShadow<Suffix>)
//   EM_TRACE_PARAMS            the source's extra parameters, with a leading comma
//   EM_TRACE_BOUNDS(UV, LEVEL) normalized (min, max) height over the level-LEVEL cell at UV
//   EM_TRACE_HEIGHT(UV)        normalized height at UV
// Heights are the view march's normalized units: the view ray enters at 1 and leaves at 0.
// The macros are undefined at the end.
//
// Traversal (maximum mipmaps, Tevs et al. 2008; quadtree displacement mapping, Drobot 2009):
// a cell whose maximum the ray clears is skipped whole and the trace steps up a level;
// otherwise it steps down. A sampled cell stays at its level.

#define EM_TRACE_CAT_(A, B) A##B
#define EM_TRACE_CAT(A, B) EM_TRACE_CAT_(A, B)

/// Light-cone visibility (before ParallaxShadowFinish) of the shadow ray from (uv0, h0); see
/// ParallaxShadowRay. Cells the ray clears by the whole cone are skipped, a cell whose minimum
/// covers the cone ends the trace dark, and only cells in between are sampled, once each at a
/// jittered point. maxIterations bounds the cells visited; the ray is taken as clear past it.
float EM_TRACE_CAT(TraceParallaxShadow, EM_TRACE_SUFFIX)(float2 uv0, float h0, ParallaxShadowRay ray, uint minLevel, uint maxIterations, float jitter EM_TRACE_PARAMS)
{
	const uint startLevel = PyramidStartLevelOf(ray.uvPerRise * ray.riseMax, minLevel, PyramidBaseCells, PyramidLevels);
	const float clearSlope = 1.0 - ParallaxShadowPenumbra;
	uint level = startLevel;
	float t = 0.0;
	float visibility = 1.0;

	[loop] for (uint i = 0; i < maxIterations && t < ray.riseMax; i++)
	{
		const float2 uv = uv0 + ray.uvPerRise * t;
		const float n = (float)(PyramidBaseCells >> level);
		const float2 cellsPerParam = ray.uvPerRise * n;
		const float tExit = min(t + PyramidCellExit(uv, n, cellsPerParam), ray.riseMax);
		const float2 bounds = EM_TRACE_BOUNDS(uv, level);

		// Fully lit across the cell: its maximum sits below the cone's lower edge, which is
		// lowest where the ray enters.
		[branch] if (bounds.y <= h0 + t * clearSlope)
		{
			t = tExit + PyramidCellNudge(cellsPerParam);
			level = min(level + 1, startLevel);
			continue;
		}
		// Fully dark: its minimum covers the cone even where the ray leaves, at its highest.
		[branch] if (bounds.x >= h0 + tExit + ray.footprint)
		{
			visibility = 0.0;
			break;
		}
		[branch] if (level > minLevel)
		{
			level--;
			continue;
		}

		const float tk = lerp(t, tExit, 0.25 + 0.5 * jitter);
		visibility = min(visibility, ParallaxShadowTapVisibility(ray, h0, tk, EM_TRACE_HEIGHT(uv0 + ray.uvPerRise * tk)));
		[branch] if (visibility <= 0.0) break;

		t = tExit + PyramidCellNudge(cellsPerParam);
	}
	return visibility;
}

#undef EM_TRACE_CAT
#undef EM_TRACE_CAT_
#undef EM_TRACE_SUFFIX
#undef EM_TRACE_PARAMS
#undef EM_TRACE_BOUNDS
#undef EM_TRACE_HEIGHT
