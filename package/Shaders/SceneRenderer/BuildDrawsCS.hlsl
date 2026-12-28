// Drawcall Limit Fix: culls this frame's draw inputs and writes their indirect draw sequences (DrawSequence, Records.h) from the
// inputs and the geometry table. Compiled to SPIR-V at runtime (ComputeProgram) with BasicRHI's descriptor-heap ABI.

#include "Common/DCLFPlacement.hlsli"
#include "Common/DeviceRef.hlsli"

#include "Common/LinearDispatch.hlsli"
#include "DrawcallLimitFix/PortalPrograms.hlsli"
#include "DrawcallLimitFix/PortalQueries.hlsli"
#include "ORGModuleServices/HzbTest.hlsli"
#include "ORGModuleServices/ViewCull.hlsli"
#include "SceneRenderer/BuildDrawsLatch.hlsli"
#include "SceneRenderer/CullEye.hlsli"
#include "SceneRenderer/FadeRoots.hlsli"
#include "SceneRenderer/FoliageVisibility.hlsli"

// Push constants hold only what is fixed for a pass across executions. Per-execution values come from the latch block, written
// just before submission, so recorded commands can be reused. Must match BuildDrawsConstants and BuildDrawsLatch in GpuLayouts.h.
cbuffer BuildDrawsConstants : register(b0)
{
	uint LatchIndex;          // ByteAddressBuffer: the latch block
	uint PushSequencesIndex;  // RWByteAddressBuffer: DrawSequence[]. ShadowViews: the views' table (StructuredBuffer<ShadowBuildView>)
	uint PushCountIndex;      // RWByteAddressBuffer: uint (zeroed before the dispatch). ShadowViews: the views' table's rows
	// Row strides for an input's y. Material row in the low bits, pipeline row from kRowPipelineShift (GpuLayouts.h), stride 0 for shadow views.
	uint MaterialRowStride;
	// Bits 4-7: the pass's culling phase; the mode and other bits come from the latch.
	uint PhaseBits;
	// One uint per object, written by the depth phases and read by the colour segment, so colour draws exactly what depth drew.
	uint VisibilityIndex;
	uint PushLatchOffset;  // this dispatch's BuildDrawsLatch, in bytes into the latch block. ShadowViews: the frame slot's region
	// Per object, the stamp of the last frame its bound was in the main frustum. Depth phase 1 only, decal, forward and refraction
	// inputs included. Feeds VisibilityEventsCS.
	uint FrustumIndex;
	// The HZB built after the depth pass, 0 when there is none, including the first frame.
	uint HzbIndex;
	uint HzbSizePacked;  // mip 0: width in the low 16 bits, height in the high 16
	uint HzbMips;
	uint CasterRowCapacity;  // ShadowCasterRows: the caster rows there is room for
	uint DecalStride;        // Colour segment: the ordinals a decal group has room for
	uint PipelineRowStride;
	// FadeStateCS's root model, 0 where unbound. Phase 1 drops an input while its root's OnVisible stops, a shadow view drops a caster
	// while its root fades, and every dispatch picks a LOD skin's level by the root's.
	uint FadeRootsIndex;
	// Shadow views and colour. Each object's strict-light gate, which the latch's StrictGatesIndex verdicts refer to. 0 elsewhere.
	uint ObjectGatesIndex;
	// Shadow views and depth phases. A bucket count word per bucket. 0 elsewhere.
	uint PushBucketCountsIndex;
	// Shadow views and depth. Each geometry slot's first index in the index pool, ~0 without one.
	uint PoolFirstsIndex;
	// Main query preparation. Each root's program. Draw construction reads MemberResultsIndex instead. ViewFaces: the set's face count.
	uint RootProgramsIndex;
	// Main depth phases. The pose groups the posed foliage vertices have room for.
	uint FoliagePoseGroups;
	// Colour segment. A count word per plain bucket. 0 elsewhere.
	uint PlainCountsIndex;
	uint MemberQueriesIndex;  // ViewFaces: each face's bucket count words, the stride of its face-major counts. Main: the foliage numbers
	uint MemberResultsIndex;
	uint MemberClaimsIndex;  // Main: the foliage records
	// Depth phases. Phase 1 appends its OccludedRetest inputs here and grows phase 2's dispatch by a group per 64 entries.
	// Phase 2 runs over the list. 0 makes phase 2 run over every input.
	uint RetestsIndex;
	uint RetestDispatchIndex;
}

// Some entry points use a word for something else. Their names for it:
#define ShadowViewsIndex PushSequencesIndex
#define ShadowViewRows PushCountIndex
#define FaceCount RootProgramsIndex
#define FaceBucketStride MemberQueriesIndex
#define MainFoliageNumbersIndex MemberQueriesIndex
#define MainFoliageRecordsIndex MemberClaimsIndex

// The view being built. From the push constants, or under ShadowViews from each view's row in turn.
static uint SequencesIndex;
static uint CountIndex;
static uint LatchOffset;
static uint BucketCountsIndex;
static uint BucketCountsBase;  // bytes: a face's first word in face-major bucket counts
// Depth phase 1, from its latch: the camera that drew the depth pyramid, bytes into the latch block. 0 for none.
static uint PyramidCameraOffset;
// A shadow view's shared caster rows, and each object's first row in them. 0 elsewhere.
static uint CasterRowsIndex;
static uint CasterFirstsIndex;
// The main view's foliage drawn as IDs (FoliageVisibility.hlsli): the draws' records, and per object the number of its first draw. 0
// elsewhere and without the path.
static uint FoliageRecordsIndex;
static uint FoliageNumbersIndex;

// FadeStateCS's states as the previous frame published them.
static uint FadeStatesIndex;
// The frame's fade seeds, two rows per slot.
static uint FadeSeedsIndex;

// A root's state until FadeStateCS first updates its generation (FadeRows.hlsli). DCLFAlphaFadeFrom (DCLFObjects.hlsli) and
// VisibilityEventsCS's TrackFade take it the same way.
FadeNodeState SeedState(uint a_root, FadeRootStatic a_row)
{
	if (FadeSeedsIndex != 0) {
		StructuredBuffer<FadeRootStatic> seeds = ResourceDescriptorHeap[FadeSeedsIndex];
		uint count, stride;
		seeds.GetDimensions(count, stride);
		const uint at = FadeSeedRow(a_root, a_row.Bits);
		if (at < count && seeds[at].Generation == a_row.Generation)
			return seeds[at].Initial;
	}
	FadeNodeState state = a_row.Initial;
	if (FadeUnreached(state.CurrentFade, state.Flags))
		state.CurrentFade = 0.0;
	return state;
}

// A root's fade state. Without a state binding, or with another generation's state, FadeStateCS has not written it, so the seed.
FadeNodeState RootState(uint a_root, FadeRootStatic a_row)
{
	if (FadeStatesIndex != 0) {
		StructuredBuffer<FadeNodeState> fadeStates = ResourceDescriptorHeap[FadeStatesIndex];
		const FadeNodeState state = fadeStates[a_root];
		if (state.Generation == a_row.Generation)
			return state;
	}
	return SeedState(a_root, a_row);
}

// Whether a fade root decides on its members' draws, and whether it drops them. FadeStateCS's verdict when it has updated the root,
// else the one its seed carries. Without either, a root at fade 0 or fadeAmount 0 draws nothing, whatever its distance: OnVisible stops
// at it. A root of another class, or of LOD type 6, ignores fadeAmount.
bool RootDecides(uint a_root, out bool a_hidden)
{
	a_hidden = false;
	if (min(~a_root, FadeRootsIndex) == 0u)
		return false;
	StructuredBuffer<FadeRootStatic> fadeRoots = ResourceDescriptorHeap[FadeRootsIndex];
	const FadeRootStatic row = fadeRoots[a_root];
	if (row.Generation == 0)
		return false;
	const FadeNodeState state = RootState(a_root, row);
	if ((state.Verdict & kFadeVerdictServiced) != 0) {
		a_hidden = (state.Verdict & kFadeVerdictDrawn) == 0;
		return true;
	}
	const bool unstepped = state.Frame == 0;
	const bool takesAmount = (row.Bits & 3u) != 3u && ((state.Levels >> 8) & 0xFu) != 6u;
	a_hidden = (unstepped && !(state.CurrentFade > 0.0)) || (takesAmount && row.FadeAmount == 0.0);
	return a_hidden;
}

// Whether a fade root slot is not fully faded in. ~0u means no root.
bool RootFading(uint a_root)
{
	if (a_root == 0xFFFFFFFFu)
		return false;
	StructuredBuffer<FadeRootStatic> fadeRoots = ResourceDescriptorHeap[FadeRootsIndex];
	const FadeRootStatic row = fadeRoots[a_root];
	return RootState(a_root, row).CurrentFade < 1.0;
}

// The level a LOD skin is drawn at, its root's (+0x152 & 0xF), as GetRenderPasses gives every view's pass. 3 without a root's state.
// a_copy is set while the root crosses levels: the hint-10 copy, what level L+1 draws and L does not, is drawn too, with the cross-fade
// factor as alpha. Main views only.
uint LodLevel(uint a_root, bool a_main, out bool a_copy)
{
	a_copy = false;
	// One compare for every null guard, because AMD's compiler for RDNA2 can fold a value to 0 past an early exit on an || of == 0 tests.
	// ~a_root is zero only for the no-root sentinel.
	if (min(~a_root, min(FadeRootsIndex, FadeStatesIndex)) == 0u)
		return 3;
	StructuredBuffer<FadeRootStatic> fadeRoots = ResourceDescriptorHeap[FadeRootsIndex];
	const FadeRootStatic row = fadeRoots[a_root];
	StructuredBuffer<FadeNodeState> fadeStates = ResourceDescriptorHeap[FadeStatesIndex];
	FadeNodeState state = fadeStates[a_root];
	if (state.Generation != row.Generation)
		state = SeedState(a_root, row);
	const uint level = min(state.Levels & 0xFu, 3u);
	a_copy = a_main && ((state.Levels >> 8) & 0x70u) != 0x20u && level < 3 && int(state.Blend * 31.0) > 0;
	return level;
}

// Whether OnVisible stops at a fade root for a cull without cameraRelatedUpdates, such as the occlusion maps. An unsettled root
// recurses only while its fade is above 0 and its fadeAmount is not 0.
bool FadedOutOfOcclusion(uint a_root)
{
	if (a_root == 0xFFFFFFFFu)
		return false;
	StructuredBuffer<FadeRootStatic> fadeRoots = ResourceDescriptorHeap[FadeRootsIndex];
	const FadeRootStatic row = fadeRoots[a_root];
	const FadeNodeState state = RootState(a_root, row);
	if ((state.Flags & kFadeFlagSettled) != 0 && row.FadeAmount == 1.0 && state.CurrentFade == 1.0)
		return false;
	return !(state.CurrentFade > 0.0) || row.FadeAmount == 0.0;
}

// Per-execution values from the latch. Its first three words are this dispatch's indirect arguments.
static uint DrawCount;
// Bits 0-3 mode (0 off, 1 frustum, 2 frustum then HZB), 4-7 phase (push constants), bit 9 NoNearPlane.
static uint CullFlags;
// BuildDrawsLatch::viewExcludedFeatureBits: a sun view drops shadow inputs whose sun caster exclusion meets it. 0 elsewhere.
static uint ViewExcludedFeatureBits;
// A word without the current stamp counts as visible to the colour segment. A needless draw fails its EQUAL test, while a stale
// "hidden" would drop an object that has depth and nothing else to shade it.
static uint VisibilityStamp;
// Depth segment: the stamp of the last render that stamped before this one, as "in view last frame". 0xFFFFFFFF matches none.
static uint PreviousVisibilityStamp;
// The HZB covers a larger power-of-two area, so this is the image-to-HZB UV ratio, 16-bit fixed point.
// Without it the test samples the far-plane padding and the HZB looks empty.
static uint HzbUvScalePacked;
// Camera-relative view-projection. World positions are made relative to the cull eye first.
static float4x4 ViewProj;
static float3 CullEye;
// Added to a bound's radius in tests on absolute positions, so rounding cannot cull.
static float CullMargin;
// A shadow view's caster volume in absolute world space, inside where dot(normal, p) - constant >= 0. 0 for the main camera.
static uint CullPlaneMask;
static float4 CullPlanes[6];
// A shadow view's pipeline map row, giving each key slot's pipeline under the view's rasterizer state. 0 for the main camera.
static uint PipelineMapOffset;
static uint SlotLayoutsOffset;  // a shadow view's key slot vertex layouts, 0 for none
// Main colour pass. kSunTestOn when the sun test applies, and the cascades' latch offset.
static uint SunState;
static const uint kSunTestOn = 0x80000000u;  // Mirrors kSunTestOn
static uint SunCascadeOffset;
// A sun view's full-frustum processes' latch offset, shared by the slot's sun views. 0 for no entry test.
static uint SunEntryOffset;
static const uint kSunRegionHeader = 16;        // Mirrors kSunRegionHeader
static const uint kSunCascadeBytes = 208;       // Mirrors sizeof(GpuCascade)
static const uint kSunEntryProcessBytes = 112;  // Mirrors sizeof(SunEntryProcess)
// Colour pass. Local shadow lights' latch offset. 0 for none.
static uint LocalShadowOffset;
static const uint kShadowVolumeBytes = 240;  // Mirrors sizeof(GpuShadowVolume)
// Caps on the latch's region counts, far above what the CPU writes: a count read from a stale or unwritten region would otherwise
// loop until the device is lost.
static const uint kMaxLatchRegionEntries = 1024;
// Depth segment: the main camera's position and LOD factor (kObjectFadeTest).
static float4 FadeEye;
// Depth segment: the tree height test's base and limit (kObjectHeightTest); limit +infinity when off.
static float2 TreeHeight;
// A shadow view's bucket table, giving each bucket its sequence range. 0 elsewhere.
static uint BucketTableOffset;
// Depth phases: each pipeline slot's bucket (latch bytes).
static uint BucketMapOffset;
// The view types this dispatch draws, 0 for every input.
static uint ViewBits;
// A focus view's target fade root slot + 1, which the input's root word must name. 0 for no test.
static uint FocusRoot;
// Depth segment while Terrain Blending holds the terrain. Its eye, and its near distance in w, 0 for no test.
static float4 TerrainNear;
// The colour segment's bucket map, in latch bytes. 0 for none.
static uint PlainMapOffset;
// The frame's light context atlas and strict gates, and a portal-strict point light view's atlas entry + 1.
static uint LightContextsIndex;
static uint StrictGatesIndex;
static uint StrictContext;
// A sun view under kCullMinTexels. The least bound radius a caster keeps, in world units.
static float MinCasterRadius;
// A view set's least projected radius in pixels, and its projection's pixels per unit at unit distance (kCullMinProjected).
static float MinPixels;
static float PixelScale;

// The placement rows the culling reads.
struct PlacementRows
{
	float4 rows[10];
};
static const uint kObjectBoundRow = 6;     // Mirrors offsetof(BindlessPlacement, bound) / 16
static const uint kObjectSunEntryRow = 7;  // Mirrors offsetof(BindlessPlacement, sunEntry) / 16
static const uint kObjectFadeNodeRow = 8;  // Mirrors offsetof(BindlessPlacement, lodFadeNode) / 16
// The frame's DCLFPixelObjectRow per object.
static const uint kPixelObjectRowBytes = 48;  // Mirrors kPixelObjectRowBytes
// The frame's 160-byte placement rows. A move rewrites the row, never the inputs.
static uint PlacementsIndex;
// The installed publication's payload buffers.
static uint InputsBuffer;
static uint GeometriesBuffer;
static uint MaterialRowsLo;
static uint MaterialRowsHi;
static uint PipelineRowsLo;
static uint PipelineRowsHi;
// The installed material rows' buffer view ref, for reading their headers.
static uint2 MaterialRowsRef;
float4 ObjectRow(uint a_object, uint a_row)
{
	StructuredBuffer<PlacementRows> placements = ResourceDescriptorHeap[PlacementsIndex];
	return placements[a_object].rows[a_row];
}

// Whether a decal's distance fade is over, where GetRenderPasses registers no pass: the alpha of the frame's row, which the depth
// segment wrote first (DCLFObjects.hlsli, DCLFPixelObjectRow: MaterialData.z). Only a decal that fades by distance is asked.
bool DecalFadedOut(uint a_object)
{
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint3 rows = latch.Load3(LatchOffset + kLatchFrameRows);
	// Without a row to read (a null ref counts no rows) nothing is faded out.
	if (a_object >= rows.z)
		return false;
	if ((uint(max(ObjectRow(a_object, kObjectFadeNodeRow).w, 0.0)) & kLodFadeDecal) == 0u)
		return false;
	return DeviceLoadUniform(float, DeviceRefAdd(rows.xy, a_object * kPixelObjectRowBytes + 8)) <= 0.0;
}

void LoadViewLatch()
{
	FoliageRecordsIndex = 0;
	FoliageNumbersIndex = 0;
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint4 head = latch.Load4(LatchOffset + kLatchDrawCount);
	DrawCount = head.x;
	CullFlags = (head.y & ~0xF0u) | (PhaseBits & 0xF0u);
	VisibilityStamp = head.z;
	PreviousVisibilityStamp = latch.Load(LatchOffset + kLatchPreviousVisibilityStamp);
	HzbUvScalePacked = head.w;
	CullPlaneMask = latch.Load(LatchOffset + kLatchCullPlaneMask);
	[unroll] for (uint p = 0; p < 6; ++p)
		CullPlanes[p] = asfloat(latch.Load4(LatchOffset + kLatchCullPlanes + p * 16));
	ViewProj = LatchViewProj(latch, LatchOffset);
	const float4 cullEye = LatchCullEye(latch, LatchOffset);
	CullEye = cullEye.xyz;
	CullMargin = cullEye.w;
	PipelineMapOffset = latch.Load(LatchOffset + kLatchPipelineMap);
	SlotLayoutsOffset = latch.Load(LatchOffset + kLatchSlotLayouts);
	MinCasterRadius = asfloat(latch.Load(LatchOffset + kLatchMinCasterRadius));
	const float2 projected = asfloat(latch.Load2(LatchOffset + kLatchMinPixels));
	MinPixels = projected.x;
	PixelScale = projected.y;
	SunState = latch.Load(LatchOffset + kLatchSunState);
	TreeHeight = asfloat(latch.Load2(LatchOffset + kLatchTreeHeight));
	FadeEye = asfloat(latch.Load4(LatchOffset + kLatchFadeEye));
	const uint3 sunRegions = latch.Load3(LatchOffset + kLatchSunRegions);
	SunCascadeOffset = sunRegions.x;
	SunEntryOffset = sunRegions.y;
	LocalShadowOffset = sunRegions.z;
	// Each depth phase has its own bucket table; they share the slot-to-bucket map.
	BucketTableOffset = latch.Load(LatchOffset + (((PhaseBits >> 4) & 0xFu) == 2 ? kLatchPhaseTwoBucketTable : kLatchBucketTable));
	const uint2 tail = latch.Load2(LatchOffset + kLatchPyramidCamera);
	PyramidCameraOffset = tail.x;
	ViewExcludedFeatureBits = tail.y;
	BucketMapOffset = latch.Load(LatchOffset + kLatchBucketMap);
	FadeStatesIndex = latch.Load(LatchOffset + kLatchFadeStates);
	PlacementsIndex = latch.Load(LatchOffset + kLatchPlacements);
	FadeSeedsIndex = latch.Load(LatchOffset + kLatchFadeSeeds);
	// The installed publication's payload, the scene list, the geometry table and the rows.
	const uint4 payload = latch.Load4(LatchOffset + kLatchPayload);
	const uint4 rows = latch.Load4(LatchOffset + kLatchRows);
	InputsBuffer = payload.x;
	GeometriesBuffer = payload.y;
	ViewBits = payload.z;
	FocusRoot = payload.w;
	TerrainNear = asfloat(latch.Load4(LatchOffset + kLatchTerrainNear));
	const uint3 strict = latch.Load3(LatchOffset + kLatchStrictLights);
	LightContextsIndex = strict.x;
	StrictGatesIndex = strict.y;
	StrictContext = strict.z;
	PlainMapOffset = latch.Load(LatchOffset + kLatchPlainMap);
	MaterialRowsLo = rows.x;
	MaterialRowsHi = rows.y;
	PipelineRowsLo = rows.z;
	PipelineRowsHi = rows.w;
	MaterialRowsRef = latch.Load2(LatchOffset + kLatchMaterialRowsRef);
}

// The dispatch's single view, from the push constants.
void LoadLatch()
{
	SequencesIndex = PushSequencesIndex;
	CountIndex = PushCountIndex;
	LatchOffset = PushLatchOffset;
	BucketCountsIndex = PushBucketCountsIndex;
	BucketCountsBase = 0;
	CasterRowsIndex = 0;
	CasterFirstsIndex = 0;
	LoadViewLatch();
}

// Light Limit Fix's shadow mask for an input, matching the main pass's selection. Lights whose sphere and planes contain the bound,
// less those that skip landscape, and portal-strict lights whose gate the object does not pass.
uint LocalShadowMask(float3 a_centre, float a_radius, bool a_landscape, uint a_object)
{
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint volumes = min(latch.Load(LocalShadowOffset), kMaxLatchRegionEntries);
	uint mask = 0;
	[loop] for (uint v = 0; v < volumes; ++v)
	{
		const uint record = LocalShadowOffset + kSunRegionHeader + v * kShadowVolumeBytes;
		const uint4 head = latch.Load4(record);  // plane masks, mask bit, landscape
		const uint landscapeSkip = a_landscape && head.w == 0 ? 1u : 0u;
		if (((mask & head.z) | landscapeSkip) != 0u)
			continue;
		const float4 sphere = asfloat(latch.Load4(record + 16));
		const float3 offset = a_centre - sphere.xyz;
		const float reach = sphere.w + a_radius;
		if (dot(offset, offset) > reach * reach)
			continue;
		bool inside = true;
		[loop] for (uint p = 0; p < 12 && inside; ++p)
		{
			const uint planeMask = p < 6 ? head.x : head.y;
			if ((planeMask & (1u << (p % 6))) == 0)
				continue;
			const float4 plane = asfloat(latch.Load4(record + 32 + p * 16));
			inside = dot(plane.xyz, a_centre) - plane.w >= -a_radius;
		}
		const uint portalContext = latch.Load(record + 224);
		if (inside && portalContext != 0 && StrictGateRejects(StrictGatesIndex, LightContextsIndex, ObjectGatesIndex, portalContext - 1, a_object, a_centre, a_radius))
			inside = false;
		if (inside)
			mask |= head.z;
	}
	return mask;
}

// Whether the bound meets any cascade, using SunAccumulation's sphere test as the engine's cascade culls do.
bool InSunCascades(float3 a_centre, float a_radius)
{
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint cascades = min(latch.Load(SunCascadeOffset), kMaxLatchRegionEntries);
	[loop] for (uint c = 0; c < cascades; ++c)
	{
		const uint record = SunCascadeOffset + kSunRegionHeader + c * kSunCascadeBytes;
		const uint2 masks = latch.Load2(record);
		bool inside = true;
		[loop] for (uint p = 0; p < 12 && inside; ++p)
		{
			const uint mask = p < 6 ? masks.x : masks.y;
			if ((mask & (1u << (p % 6))) == 0)
				continue;
			const float4 plane = asfloat(latch.Load4(record + 16 + p * 16));
			inside = dot(plane.xyz, a_centre) - plane.w >= -a_radius;
		}
		if (inside)
			return true;
	}
	return false;
}

// Whether an entry sphere is outside every full-frustum process. None means no verdict.
bool OutsideSunEntry(float4 a_entry)
{
	if (SunEntryOffset == 0)
		return false;
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint processes = min(latch.Load(SunEntryOffset), kMaxLatchRegionEntries);
	if (processes == 0)
		return false;
	[loop] for (uint process = 0; process < processes; ++process)
	{
		const uint record = SunEntryOffset + kSunRegionHeader + process * kSunEntryProcessBytes;
		const uint mask = latch.Load(record);
		bool outside = false;
		[loop] for (uint p = 0; p < 6 && !outside; ++p)
		{
			if ((mask & (1u << p)) == 0)
				continue;
			const float4 plane = asfloat(latch.Load4(record + 16 + p * 16));
			outside = dot(plane.xyz, a_entry.xyz) - plane.w < -(a_entry.w + CullMargin);
		}
		if (!outside)
			return false;
	}
	return true;
}

// kNoPipeline drops the draw rather than execute an index outside the set. The CPU never lets an input reach it.
static const uint kNoPipeline = 0xFFFFFFFFu;  // Mirrors SceneRenderer::kNoPipeline
uint DrawPipeline(uint a_input)
{
	if (PipelineMapOffset == 0)
		return a_input;
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	return latch.Load(PipelineMapOffset + a_input * 4);
}

uint CullMode() { return CullFlags & 0xF; }
// 1 is depth phase 1, against last frame's HZB. 2 is depth phase 2, against this frame's HZB over what phase 1 rejected.
// 3 is the colour segment, which only reads what the two phases decided.
uint CullPhase() { return (CullFlags >> 4) & 0xF; }
static const uint kPhaseSingle = 0;
static const uint kPhaseOne = 1;
static const uint kPhaseTwo = 2;
static const uint kPhaseColour = 3;

// Frustum rejection is final. A phase 1 occlusion rejection is provisional, since it uses last frame's depth.
static const uint kVisibilityOccludedRetest = 0;  // Mirrors kVisibilityOccludedRetest
static const uint kVisibilityVisible = 1;         // Mirrors kVisibilityVisible
static const uint kVisibilityRejectedFinal = 2;   // Mirrors kVisibilityRejectedFinal
// Written only by the colour segment, for an object it drew with no verdict published this frame.
static const uint kVisibilityUnpublished = 3;  // Mirrors kVisibilityUnpublished
// Verdict in bits 0-1, depth-drawn bit 2, colour-drawn bit 3, stamp above. Depth without colour, or the reverse, is visible damage.
static const uint kVisibilityVerdictMask = 3;  // Mirrors kVisibilityVerdictMask
static const uint kVisibilityDepthDrawn = 4;   // Mirrors kVisibilityDepthDrawn
static const uint kVisibilityColourDrawn = 8;  // Mirrors kVisibilityColourDrawn
static const uint kVisibilityStampShift = 4;   // Mirrors kVisibilityStampShift
// A deferred range object's (water's) verdict. Visible means appended; the others name the test that dropped it. Nothing on the GPU
// reads these words back. The diagnostic capture reads them (Features/Water/Diagnostics/WaterShapes.h).
static const uint kDeferredFrustum = kVisibilityRejectedFinal;    // Mirrors kDeferredFrustum
static const uint kDeferredOccluded = kVisibilityOccludedRetest;  // Mirrors kDeferredOccluded: the HZB. Final: no phase 2 runs over deferred inputs
static const uint kDeferredUndrawable = kVisibilityUnpublished;   // Mirrors kDeferredUndrawable: the input has no drawable key
// A clamped shadow view pancakes casters in front of its near plane onto it, so keep them.
bool NoNearPlane() { return (CullFlags & kCullNoNearPlane) != 0; }
// The volumetric lighting copy of a cascade: no object casts into that copy alone, so its view draws nothing.
bool NoCasters() { return (CullFlags & kCullNoCasters) != 0; }
// A sun view: an input whose entry is outside the full-frustum processes is not a caster.
bool SunEntry() { return (CullFlags & kCullSunEntry) != 0; }
// The world map hides the world: 1 where an input's kObjectMapHidden bit drops it in this view.
uint MapHides() { return (CullFlags >> kCullMapHidesShift) & 1; }
// Skylighting's occlusion map draws nothing with a bound radius of 32 or less.
bool MinRadius() { return (CullFlags & kCullMinRadius) != 0; }
// The occlusion map tests fade roots as OnVisible without cameraRelatedUpdates.
bool FadeOnVisible() { return (CullFlags & kCullFadeOnVisible) != 0; }
// A sun view skips casters whose radius projects to fewer texels than the threshold.
bool MinTexels() { return (CullFlags & kCullMinTexels) != 0; }
// A point light hemisphere is culled by the light's sphere and equatorial plane, as BSParabolicCullingProcess does, not by the
// view-projection. Front takes ViewCullParabolicMask's codes 1 and 3, back takes 2 and 3.
bool Parabolic() { return (CullFlags & kCullParabolic) != 0; }
// Object word bit 30 marks a LOD cross-fade copy. The pixel stage uses the cross-fade factor as alpha.
static const uint kObjectCrossfadeCopy = 1u << 30;  // Mirrors kCrossfadeCopyBit
// The key word a view reads. 0 for pipeline and rows, 1 for a caster's shadow key, 2 and 3 for an occlusion map's keys.
uint KeyWord() { return (CullFlags >> kCullKeyShift) & 3; }

// Object flags from Records.h. The object word also marks a draw that misses every cascade, for the pixel stage.
static const uint kObjectMapHiddenShift = 23;
static const uint kObjectMapHidden = 1u << kObjectMapHiddenShift;  // Mirrors kObjectMapHidden
static const uint kObjectSunTest = 1u << 26;                       // Mirrors kObjectSunTest
static const uint kObjectSunMiss = 1u << 31;                       // Mirrors kObjectSunMiss
// The object word's local shadow lights, and a landscape flag.
static const uint kObjectLocalShadowShift = 26;       // Mirrors kObjectLocalShadowShift
static const uint kObjectLandscapeLights = 1u << 29;  // Mirrors kObjectLandscapeLights
// Under a fade root with a fade-out distance, phase 1 drops it past that distance unless it was in view last frame.
static const uint kObjectFadeTest = 1u << 27;  // Mirrors kObjectFadeTest
// A resident tree, dropped by phase 1 where BSTreeNode::OnVisible's height test would.
static const uint kObjectHeightTest = 1u << 28;  // Mirrors kObjectHeightTest
// A decal, group in bits 20-21. Never an occluder or depth input. The colour segment tests it once against this frame's HZB and
// stages it with its ordinal, by which ForwardSortCS puts a bucket's decals in the engine's order.
static const uint kObjectDecal = 1u << 7;  // Mirrors kObjectDecal
// With kObjectDecal this is kObjectFocusOnly. No other shadow input carries kObjectDecal.
static const uint kObjectShadowOnly = 1u << 24;                         // Mirrors kObjectShadowOnly
static const uint kObjectFocusOnly = kObjectShadowOnly | kObjectDecal;  // Mirrors kObjectFocusOnly
static const uint kObjectDecalGroupShift = 20;                          // Mirrors kObjectDecalGroupShift
// Without kObjectDecal the same bits are a terrain group. 1 is Terrain Blending's terrain, 2 the meshes it redraws after.
// The depth segment sends a group 1 draw within the near distance to its bucket's twin.
uint TerrainGroup(uint a_flags) { return (a_flags & kObjectDecal) != 0 ? 0 : (a_flags >> kObjectDecalGroupShift) & 3; }
static const uint kBucketTerrainPair = 0x80000000u;  // Mirrors kBucketTerrainPair
// A forward or refraction object. The CPU pipeline draws it.
static const uint kObjectForward = 0x80000000u;  // Mirrors kObjectForward
static const uint kBucketFoliage = 0x20000000u;  // Mirrors FoliageLayout::kZBucketFoliage. A Z-prepass bucket whose pixel stage writes IDs
// A deferred range family's object (water). The colour segment culls it once and appends it to the buckets of every deferred range
// its set index has one in. GpuLayouts.h's kViewWater.
static const uint kViewWater = 1u << 12;  // Mirrors kViewWater
// Matches TerrainBlending.cpp's test exactly.
bool TerrainNearOf(float4 a_bound) { return distance(a_bound.xyz, TerrainNear.xyz) - a_bound.w <= TerrainNear.w; }
// This input may get a sequence. The depth segment submits every candidate so the published visibility is complete.
static const uint kInputDrawable = 1u << 16;  // Mirrors kInputDrawable

// Counter words in the count buffer, zeroed before the dispatch.
static const uint kCountDrawn = 0;   // Mirrors kCountDrawnWord * 4: sequences written
static const uint kCountCulled = 4;  // Mirrors kCountCulledWord * 4: rejected by this frame's culling
static const uint kCountTested = 8;  // Mirrors kCountTestedWord * 4: looked at by the culling at all
// What a shadow view drops before culling.
static const uint kCountSunEntryOut = 12;  // Mirrors kCountSunEntryOutWord * 4
static const uint kCountMinRadius = 16;    // Mirrors kCountMinRadiusWord * 4
static const uint kCountRootFading = 20;   // Mirrors kCountRootFadingWord * 4
static const uint kCountCasters = 64;      // Mirrors kCountCastersWord * 4
static const uint kCountOccluded = 24;     // Mirrors kCountOccludedWord * 4: rejected by the HZB rather than by the frustum
// What the HZB held under tested objects, to tell a suspicious rejection count from an empty or full HZB.
static const uint kCountHzbNear = 28;     // Mirrors kCountHzbNearWord * 4: farthest depth ~0, the build wrote nothing
static const uint kCountHzbFar = 32;      // Mirrors kCountHzbFarWord * 4: farthest depth ~1, all far plane, nothing can be occluded
static const uint kCountHzbSampled = 36;  // Mirrors kCountHzbSampledWord * 4: the denominator for the two above
// One rejection, recorded in full.
static const uint kSampleTaken = 40;             // Mirrors kSampleTakenWord * 4
static const uint kSampleFarthest = 44;          // Mirrors kSampleFarthestWord * 4
static const uint kSampleNearestZ = 48;          // Mirrors kSampleNearestZWord * 4
static const uint kSampleUvMin = 52;             // Mirrors kSampleUvMinWord * 4
static const uint kSampleUvMax = 56;             // Mirrors kSampleUvMaxWord * 4
static const uint kSampleMip = 60;               // Mirrors kSampleMipWord * 4
static const uint kCountDrawnPhaseTwo = 68;      // Mirrors kCountDrawnPhaseTwoWord * 4: sequences phase 2 appended, and the count its draw reads
static const uint kCountRescuedByPhaseTwo = 72;  // Mirrors kCountRescuedByPhaseTwoWord * 4: objects phase 1 rejected and the rebuilt HZB brought back
// The decals' tallies.
static const uint kCountDecalsCulled = 84;  // Mirrors kCountDecalsCulledWord * 4
static const uint kCountDecalsTested = 88;  // Mirrors kCountDecalsTestedWord * 4
// Sun test inputs tested, and those that missed every cascade.
static const uint kCountSunTested = 92;  // Mirrors kCountSunTestedWord * 4
static const uint kCountSunMissed = 96;  // Mirrors kCountSunMissedWord * 4
// Fade test inputs found in the frustum, and those dropped.
static const uint kCountFadeTested = 100;  // Mirrors kCountFadeTestedWord * 4
static const uint kCountFadeHidden = 104;  // Mirrors kCountFadeHiddenWord * 4
// Terrain group draws appended, then phase 1's terrain group 1 inputs and those found near.
static const uint kCountTerrainGroup1 = 112;      // Mirrors kCountTerrainGroupWord * 4
static const uint kCountTerrainNearTested = 120;  // Mirrors kCountTerrainNearTestedWord * 4
static const uint kCountTerrainNear = 124;        // Mirrors kCountTerrainNearWord * 4
// Colour draws dropped: their set index has no bucket, or the bucket is full.
static const uint kCountUnplanned = 160;       // Mirrors kCountUnplannedWord * 4
static const uint kCountBucketOverflow = 164;  // Mirrors kCountBucketOverflowWord * 4
// Phase 1's retest list length, and a sun view's casters below the size threshold.
static const uint kCountRetests = 168;      // Mirrors kCountRetestsWord * 4
static const uint kCountBelowTexels = 172;  // Mirrors kCountBelowTexelsWord * 4
// Deferred range inputs tested, in the frustum, rejected by the HZB, and draws dropped for want of a bucket or room.
static const uint kCountDeferredTested = 176;    // Mirrors kCountDeferredTestedWord * 4
static const uint kCountDeferredInView = 180;    // Mirrors kCountDeferredInViewWord * 4
static const uint kCountDeferredOccluded = 184;  // Mirrors kCountDeferredOccludedWord * 4
static const uint kCountDeferredDropped = 188;   // Mirrors kCountDeferredDroppedWord * 4
// Main phase 1's member stamp rejections: inputs under a fade root with no result for this frame, other inputs with none, and
// results whose test said not visible.
static const uint kCountMemberStaleRooted = 192;  // Mirrors kCountMemberStaleRootedWord * 4
static const uint kCountMemberStale = 196;        // Mirrors kCountMemberStaleWord * 4
static const uint kCountMemberRejected = 200;     // Mirrors kCountMemberRejectedWord * 4
// Casters a shadow view dropped for want of a caster row.
static const uint kCountCasterRowsLost = 208;  // Mirrors kCountCasterRowsLostWord * 4

// The stamp in the low 28 bits, and whether the fade test dropped the object that frame.
static const uint kFrustumStampMask = 0x0FFFFFFFu;   // Mirrors kFrustumStampMask
static const uint kFrustumFadeHidden = 0x80000000u;  // Mirrors kFrustumFadeHidden

// The bucket map (Resources.h, PlainBucketPlan::map): a header with each section's bucket count, then the sections. A section holds each
// set index's bucket, then each bucket's first sequence and capacity.
static const uint kPlainMapHeaderBytes = 32;                                 // Mirrors kPlainMapHeaderWords * 4
static const uint kNoPlainBucket = 0xFFFFFFFFu;                              // Mirrors Draws::kNoBucket. GpuLayouts.h, kNoBucket
static const uint kMainSection = 1, kTerrainSection = 2, kDecalSection = 3;  // their header words
// The deferred ranges' sections follow, one per range (Resources.h, DeferredMapHeaderWord).
static const uint kDeferredSection = 4;
static const uint kDeferredRanges = 2;  // Mirrors Draws::kDeferredRanges
// In a main bucket's capacity: compute passes light the foliage of it that has a record.
static const uint kPlainBucketFoliage = 0x80000000u;  // Mirrors FoliageLayout::kMainBucketFoliage
// A set index's bucket in a section, with its range and count word. False for none.
bool PlainBucketOf(uint a_section, uint a_set, out uint a_bucket, out uint2 a_range, out uint a_countWord)
{
	a_bucket = kNoPlainBucket;
	a_range = uint2(0, 0);
	a_countWord = 0;
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint sets = PlainMapOffset != 0 ? latch.Load(PlainMapOffset) : 0u;
	// A set index past the map has no bucket.
	if (a_set >= sets)
		return false;
	// Skip the earlier sections and their buckets' count words.
	uint section = PlainMapOffset + kPlainMapHeaderBytes;
	uint earlier = 0;
	[loop] for (uint s = kMainSection; s < a_section; ++s)
	{
		const uint buckets = latch.Load(PlainMapOffset + 4 * s);
		if (buckets != 0)
			section += (sets + 2 * buckets) * 4;
		earlier += buckets;
	}
	a_bucket = latch.Load(section + a_set * 4);
	// kNoPlainBucket is past every section's count, so one unsigned compare also drops a bucket the section does not have.
	if (a_bucket >= latch.Load(PlainMapOffset + 4 * a_section))
		return false;
	a_countWord = earlier + a_bucket;
	a_range = latch.Load2(section + (sets + 2 * a_bucket) * 4);
	return true;
}

// DrawInput from GpuLayouts.h, 64 bytes.
static const uint kInputStride = 64;  // Mirrors sizeof(DrawInput)
// GeometryDraw from GpuLayouts.h, 48 bytes.
static const uint kGeometryStride = 48;        // Mirrors sizeof(GeometryDraw)
static const uint kNoNextRange = 0xFFFFFFFFu;  // Mirrors kNoNextRange
// An input's ranges word (Records.h). 0 draws its whole geometry once.
// A chain (object LOD's shown segments): every slot is linked from the first, with the count in the low bits. 0 of them draws nothing.
static const uint kRangeChain = 1u << 15;  // Mirrors kRangeChain
// A LOD skin: a level draws the first GeometryDraw::lodEnds of the indices, and level 3 all of them.
static const uint kRangeLod = 1u << 14;              // Mirrors kRangeLod
static const uint kRangeChainCount = kRangeLod - 1;  // Mirrors kRangeChainCount
// DrawSequence from Records.h, 136 bytes, 4-byte packed. Words 1-24 are the push data, laid out as DrawPipelines.h's kDrawPush*.
// The pad keeps pushed addresses 8-byte aligned for BasicRHI. Slot 1's vertex view is a face shape's positions, else slot 0 again.
static const uint kSequenceStride = 136;      // Mirrors sizeof(DrawSequence)
static const uint kSequenceDrawOffset = 116;  // Mirrors kSequenceDrawOffset
// The staged sort key words that ForwardSortCS reads.
static const uint kSequenceInstanceCount = 120;  // Mirrors offsetof(DrawSequence, instanceCount)
static const uint kSequenceVertexOffset = 128;   // Mirrors offsetof(DrawSequence, vertexOffset)
static const uint kSequenceFirstInstance = 132;  // Mirrors offsetof(DrawSequence, firstInstance)
// The rows' blocks, as DrawPipelines.h's kPipelineRow* and kMaterialRowPS.
static const uint kPipelineRowTechniquePS = 256;   // Mirrors kPipelineRowTechniquePS
static const uint kPipelineRowGeometryVS = 512;    // Mirrors kPipelineRowGeometryVS
static const uint kPipelineRowGeometryPS = 768;    // Mirrors kPipelineRowGeometryPS
static const uint kPipelineRowPermutation = 1280;  // Mirrors kPipelineRowPermutation
static const uint kMaterialRowPS = 256;            // Mirrors kMaterialRowPS
static const uint kIndexFormatR16 = 57;            // Mirrors detail::kIndexFormatR16: DXGI_FORMAT_R16_UINT
static const uint kNoStream = 0xFFFFFFFFu;         // Mirrors kNoStreamRow

// Reserves the numbers and the posed vertices' room of an object's draws in the depth phases, and starts their records.
// Returns the first draw's number, or kFoliageNumbers when the object is drawn as before.
uint FoliageVertices(uint4 a_vertexBuffer) { return min(a_vertexBuffer.z / max(a_vertexBuffer.w, 1u), 65536u); }
uint FoliageGroups(uint a_vertices) { return (a_vertices + kFoliagePoseGroup - 1) / kFoliagePoseGroup; }
uint ReserveFoliage(RWByteAddressBuffer a_count, ByteAddressBuffer a_geometries, uint a_object, uint a_links, uint a_geometry, bool a_chain)
{
	RWByteAddressBuffer numbers = ResourceDescriptorHeap[FoliageNumbersIndex];
	uint first = kFoliageNumbers;
	[branch] if (a_links <= kFoliageMaxLinks)
	{
		// The first draw of each vertex buffer poses it for the others.
		uint groups = 0;
		uint geometry = a_geometry;
		uint2 previous = uint2(0, 0);
		[loop] for (uint i = 0; i < min(a_links, kFoliageMaxLinks) && geometry != kNoNextRange; ++i)
		{
			const uint4 vertexBuffer = a_geometries.Load4(geometry * kGeometryStride);
			if (i == 0 || any(vertexBuffer.xy != previous))
				groups += FoliageGroups(FoliageVertices(vertexBuffer));
			previous = vertexBuffer.xy;
			if (a_chain)
				geometry = a_geometries.Load(geometry * kGeometryStride + 36);  // GeometryDraw::nextRange
		}
		uint number, pose;
		a_count.InterlockedAdd(kCountFoliageNumbers, a_links, number);
		a_count.InterlockedAdd(kCountFoliagePoseGroups, groups, pose);
		const bool room = number + a_links <= kFoliageNumbers && pose + groups <= FoliagePoseGroups;
		RWByteAddressBuffer records = ResourceDescriptorHeap[FoliageRecordsIndex];
		geometry = a_geometry;
		uint poser = number, posed = 0;
		// Every number below the count gets a record, so that none is an earlier frame's.
		[loop] for (uint j = 0; j < min(a_links, kFoliageMaxLinks) && number + j < kFoliageNumbers; ++j)
		{
			const bool drawn = room && geometry != kNoNextRange;
			const uint4 vertexBuffer = a_geometries.Load4((geometry != kNoNextRange ? geometry : a_geometry) * kGeometryStride);
			if (drawn && j != 0 && any(vertexBuffer.xy != previous)) {
				pose += posed;
				poser = number + j;
			}
			previous = vertexBuffer.xy;
			const uint vertices = FoliageVertices(vertexBuffer);
			posed = FoliageGroups(vertices);
			const uint base = (number + j) * kFoliageRecordStride;
			records.Store4(base + kFoliageRecordObject, uint4(drawn ? a_object : kFoliageNoObject, pose, vertices, poser));
			records.Store(base + kFoliageRecordBucket, 0);
			if (a_chain && geometry != kNoNextRange)
				geometry = a_geometries.Load(geometry * kGeometryStride + 36);
		}
		if (room)
			first = number;
	}
	if (first == kFoliageNumbers) {
		uint scratch;
		a_count.InterlockedAdd(kCountFoliageRaster, 1, scratch);
	}
	numbers.Store(a_object * 4, first);
	return first;
}

// The colour segment's record of an object's draw a_link, or kFoliageNumbers when the depth phases gave it none this frame. The word of an
// object they did not see is an old one, so the record must be one of this frame's and the object's own.
uint FoliageNumber(RWByteAddressBuffer a_count, uint a_object, uint a_link)
{
	RWByteAddressBuffer numbers = ResourceDescriptorHeap[FoliageNumbersIndex];
	RWByteAddressBuffer records = ResourceDescriptorHeap[FoliageRecordsIndex];
	const uint number = numbers.Load(a_object * 4) + a_link;
	if (number >= min(a_count.Load(kCountFoliageNumbers), kFoliageNumbers))
		return kFoliageNumbers;
	return records.Load(number * kFoliageRecordStride + kFoliageRecordObject) == a_object ? number : kFoliageNumbers;
}
uint2 AddressOf(uint a_lo, uint a_hi, uint a_offset)
{
	const uint lo = a_lo + a_offset;
	return uint2(lo, a_hi + (lo < a_lo ? 1 : 0));
}

// A bucket's sequence is a plain indexed draw from the index pool, no vertex offset, and the bucket slot as first instance.
void StoreShadowSequence(RWByteAddressBuffer sequences, uint slot, uint instance, uint4 rows, uint objectIndex, uint4 vertexBuffer,
	uint4 streamBuffer, uint4 indexBuffer, uint indexCount, uint firstIndex, uint a_poolFirst)
{
	const uint base = slot * kSequenceStride;
	const bool pooled = a_poolFirst != 0xFFFFFFFFu;
	sequences.Store(base + 0, 0);
	sequences.Store4(base + 4, rows);
	sequences.Store(base + 20, objectIndex);
	sequences.Store4(base + 24, vertexBuffer);
	sequences.Store4(base + 40, streamBuffer);
	// The rows' other blocks. A shadow view's layout maps only the material row and object word, so these are unread there.
	sequences.Store(base + 56, 0);  // the pad
	sequences.Store4(base + 60, uint4(AddressOf(rows.x, rows.y, kPipelineRowTechniquePS), AddressOf(rows.x, rows.y, kPipelineRowGeometryVS)));
	sequences.Store4(base + 76, uint4(AddressOf(rows.x, rows.y, kPipelineRowGeometryPS), AddressOf(rows.x, rows.y, kPipelineRowPermutation)));
	sequences.Store2(base + 92, AddressOf(rows.z, rows.w, kMaterialRowPS));
	sequences.Store4(base + 100, uint4(indexBuffer.xyz, kIndexFormatR16));
	sequences.Store4(base + kSequenceDrawOffset, uint4(pooled ? indexCount : 0, 1, pooled ? a_poolFirst + firstIndex : 0, 0));
	sequences.Store(base + kSequenceFirstInstance, instance);
#if defined(DCLF_BOUND_ROWS)
	// The colour draws' command signature binds the rows from the addresses before the draw's arguments (DrawPipelines.h,
	// kSequenceBoundRowsOffset). No draw reads the index buffer view they replace.
	sequences.Store4(base + kSequenceDrawOffset - 16, rows);
#elif !defined(__spirv__)
	// D3D12's SV_InstanceID does not count the first instance, so the plain draws' command signature also writes this word into the push data.
	sequences.Store(base + kSequenceDrawOffset - 4, instance);
#endif
}

// ---- Shadow view draws. Arguments go in the view's own buffer, and everything about the object goes in one shared caster row,
// laid out as the pulled vertex stage reads a DrawSequence. A row is read only by a draw this frame's culling wrote. ----
// D3D12's signature reads the first word into the draw push word, since SV_InstanceID does not count the first instance there.
static const uint kShadowDrawStride = 24;  // Mirrors kShadowDrawBytes

void StoreCasterRow(RWByteAddressBuffer a_rows, uint a_row, uint a_technique, uint4 a_rowWords, uint a_objectWord, uint4 a_vertexBuffer, uint4 a_streamBuffer)
{
	const uint base = a_row * kSequenceStride;
	a_rows.Store(base + 0, a_technique);
	a_rows.Store4(base + 4, a_rowWords);
	a_rows.Store(base + 20, a_objectWord);
	a_rows.Store4(base + 24, a_vertexBuffer);
	a_rows.Store4(base + 40, a_streamBuffer);
}

void StoreShadowDraw(RWByteAddressBuffer a_draws, uint a_slot, uint a_row, uint a_indexCount, uint a_firstIndex, uint a_poolFirst)
{
	const bool pooled = a_poolFirst != 0xFFFFFFFFu;
	const uint base = a_slot * kShadowDrawStride;
	a_draws.Store(base, a_row);
	a_draws.Store4(base + 4, uint4(pooled ? a_indexCount : 0, 1, pooled ? a_poolFirst + a_firstIndex : 0, 0));
	a_draws.Store(base + 20, a_row);
}

// An input's rows in one view family, one per draw it can make (Records.h's RangeDraws).
uint CasterSpan(uint a_ranges)
{
	if ((a_ranges & kRangeChain) != 0)
		return a_ranges & kRangeChainCount;
	return (a_ranges & kRangeLod) != 0 ? 2u : 1u;
}

// ---- The one place a draw's material row address is computed. ----
uint2 MaterialRowAddress(uint a_materialSlot)
{
	const uint2 installed = AddressOf(MaterialRowsLo, MaterialRowsHi, a_materialSlot * MaterialRowStride);
	// A row a frame patch writes is drawn from the frame's patched copy, which TextureTransformsCS made before this frame's draws.
	// 0 means no copy this frame, so use the installed row.
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint2 copyRows = latch.Load2(LatchOffset + kLatchAnimatedRows);
	if ((copyRows.x | copyRows.y) == 0)
		return installed;
	// A row past the copy's count (BuildDrawsLatch::animatedRowsCount) has no copy this frame. The no-row value 0xFFFFFFFF is past
	// every count, so one unsigned compare covers both.
	const uint animatedRow = DeviceLoad(uint, DeviceRefAdd(MaterialRowsRef, a_materialSlot * MaterialRowStride + 768), 4);
	if (animatedRow >= latch.Load(LatchOffset + kLatchAnimatedRowsCount))
		return installed;
	return AddressOf(copyRows.x, copyRows.y, animatedRow * 1024);  // kMaterialRowBytes
}

// An input's packed rows as addresses, the draw's first four push words.
uint4 RowsOf(uint a_rows)
{
	const uint2 pipelineRow = PipelineRowStride ? AddressOf(PipelineRowsLo, PipelineRowsHi, (a_rows >> 16) * PipelineRowStride) : uint2(0, 0);
	const uint2 materialRow = MaterialRowAddress(a_rows & 0xFFFFu);
	return uint4(pipelineRow, materialRow);
}

// Appends a deferred range object's draw to its set index's bucket in each deferred range. Pooled, the slot as instance, as the plain
// main buckets' draws. Deferred families draw unskinned shapes: one draw of the input's geometry, or for a ranged shape (sub-index LOD
// water) one draw per drawn range along its chain, and none while the engine has every segment off, as the engine draws it.
void AppendDeferred(uint a_set, uint4 a_rows, uint a_objectWord, uint a_geometry, uint a_ranges, uint a_streamIndex)
{
	ByteAddressBuffer geometries = ResourceDescriptorHeap[GeometriesBuffer];
	RWByteAddressBuffer sequences = ResourceDescriptorHeap[SequencesIndex];
	RWByteAddressBuffer count = ResourceDescriptorHeap[CountIndex];
	RWByteAddressBuffer plainCounts = ResourceDescriptorHeap[PlainCountsIndex];
	ByteAddressBuffer poolFirsts = ResourceDescriptorHeap[PoolFirstsIndex];
	const bool chain = (a_ranges & kRangeChain) != 0;
	// As the main draws' walk: the cap keeps a stale or cyclic chain from walking 16383 links.
	const uint links = chain ? min(a_ranges & kRangeChainCount, 1024u) : 1u;
	const bool streamed = a_streamIndex != kNoStream;
	const uint4 streamBuffer = streamed ? geometries.Load4(a_streamIndex * kGeometryStride) : uint4(0, 0, 0, 0);
	uint scratch;
	bool any = false;
	[loop] for (uint r = 0; r < kDeferredRanges; ++r)
	{
		uint bucket, countWord;
		uint2 range;
		if (!PlainBucketOf(kDeferredSection + r, a_set, bucket, range, countWord))
			continue;  // the set index does not draw in this range
		any = true;
		uint geometry = a_geometry;
		[loop] for (uint link = 0; link < links && geometry != kNoNextRange; ++link)
		{
			const uint geometryOffset = geometry * kGeometryStride;
			uint taken;
			plainCounts.InterlockedAdd(countWord * 4, 1, taken);
			if (taken >= range.y) {
				count.InterlockedAdd(kCountDeferredDropped, 1, scratch);
			} else {
				const uint4 vertexBuffer = geometries.Load4(geometryOffset);
				const uint4 indexBuffer = geometries.Load4(geometryOffset + 16);
				const uint firstIndex = geometries.Load(geometryOffset + 32);
				StoreShadowSequence(sequences, range.x + taken, taken, a_rows, a_objectWord, vertexBuffer, streamed ? streamBuffer : vertexBuffer, indexBuffer,
					indexBuffer.w, firstIndex, poolFirsts.Load(geometry * 4));
			}
			geometry = geometries.Load(geometryOffset + 36);  // GeometryDraw::nextRange
		}
	}
	// A deferred input whose set index has no bucket anywhere is drawn by nobody.
	if (!any)
		count.InterlockedAdd(kCountDeferredDropped, 1, scratch);
}

// The latch's absolute planes, then its projected frustum (ViewCull.hlsli).
bool Culled(float3 boundCentre, float boundRadius)
{
	// The caster volume's planes are absolute, so the margin keeps rounding from culling.
	[unroll] for (uint p = 0; p < 6; ++p)
	{
		if ((CullPlaneMask & (1u << p)) && ViewCullPlaneReject(CullPlanes[p], boundCentre, boundRadius, CullMargin))
			return true;
	}
	// Corners project eye-relative, so large terms never cancel in float.
	const precise float3 centre = boundCentre - CullEye;
	return ViewCullCornersReject(ViewProj, centre, boundRadius, !NoNearPlane());
}

// A view set's sphere reach (kCullSphere, the sphere in CullPlanes[5]) and least projected size (kCullMinProjected).
bool ReachRejected(float3 a_centre, float a_radius)
{
	// Absolute, so the margin grows the sphere, as for the parabolic sphere.
	if ((CullFlags & kCullSphere) != 0 && ViewCullSphereReject(float4(CullPlanes[5].xyz, CullPlanes[5].w + CullMargin), a_centre, a_radius))
		return true;
	if ((CullFlags & kCullMinProjected) != 0) {
		const precise float3 fromEye = a_centre - CullEye;
		return ViewCullProjectedReject(fromEye, a_radius, PixelScale, MinPixels);
	}
	return false;
}

bool ParabolicRejected(float3 a_centre, float a_radius)
{
	// Absolute, so the margin grows the sphere. The plane moves only for the back hemisphere, whose test a bound near the plane can fail.
	const bool back = (CullFlags & kCullParabolicBack) != 0;
	const float4 sphere = float4(CullPlanes[0].xyz, CullPlanes[0].w + CullMargin);
	const float4 plane = float4(CullPlanes[1].xyz, CullPlanes[1].w + (back ? CullMargin : 0.0));
	const uint code = ViewCullParabolicMask(float4(a_centre, a_radius), sphere, plane, (CullFlags & kCullParabolicBothSides) != 0);
	return back ? (code & 2u) == 0 : (code & 1u) == 0;
}

// The engine's bound can be a little too small: a skinned bound may miss parts of a pose, and leaf animation and tree wind move
// vertices in the vertex shader. Neither has a known limit here, so 5% is an allowance and no proof.
static const float kOcclusionBoundScale = 1.05;

// Occlusion against the HZB, with diagnostic counters. Depth phase 1 projects with the camera that drew the HZB when its latch
// names one, so the bound and the depths it is tested against are in the same view.
bool Occluded(float3 boundCentre, float boundRadius)
{
	HzbView view;
	view.ViewProj = ViewProj;
	view.Eye = CullEye;
	if (PyramidCameraOffset != 0 && CullPhase() == kPhaseOne) {
		ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
		view.ViewProj = float4x4(asfloat(latch.Load4(PyramidCameraOffset)), asfloat(latch.Load4(PyramidCameraOffset + 16)),
			asfloat(latch.Load4(PyramidCameraOffset + 32)), asfloat(latch.Load4(PyramidCameraOffset + 48)));
		view.Eye = asfloat(latch.Load3(PyramidCameraOffset + 64));
	}
	view.Index = HzbIndex;
	view.BaseSize = HzbUnpackSize(HzbSizePacked);
	view.Mips = HzbMips;
	view.UvScale = HzbUnpackUvScale(HzbUvScalePacked);
	const HzbResult result = HzbTestSphere(view, boundCentre, boundRadius * kOcclusionBoundScale);
	if (!result.Sampled)
		return false;

	RWByteAddressBuffer counters = ResourceDescriptorHeap[CountIndex];
	uint scratch;
	counters.InterlockedAdd(kCountHzbSampled, 1, scratch);
	if (result.Farthest <= 1e-6)
		counters.InterlockedAdd(kCountHzbNear, 1, scratch);
	else if (result.Farthest >= 0.9999)
		counters.InterlockedAdd(kCountHzbFar, 1, scratch);

	// The dispatch's first rejection in full, so a suspicious count can be read.
	if (result.Occluded) {
		uint previous;
		counters.InterlockedCompareExchange(kSampleTaken, 0, 1, previous);
		if (previous == 0) {
			counters.Store(kSampleFarthest, asuint(result.Farthest));
			counters.Store(kSampleNearestZ, asuint(result.NearestZ));
			counters.Store(kSampleUvMin, (uint(saturate(result.UvMin.x) * 65535.0) & 0xFFFF) | (uint(saturate(result.UvMin.y) * 65535.0) << 16));
			counters.Store(kSampleUvMax, (uint(saturate(result.UvMax.x) * 65535.0) & 0xFFFF) | (uint(saturate(result.UvMax.y) * 65535.0) << 16));
			counters.Store(kSampleMip, uint(result.Mip));
		}
	}
	return result.Occluded;
}

// Stamps the feedback word of a phase 1 input that passed the frustum and portal test, and returns whether its root's fade dropped it.
bool StampFrustum(ByteAddressBuffer a_inputs, uint a_inputOffset, uint a_flags, uint a_objectIndex, bool a_count)
{
	RWByteAddressBuffer count = ResourceDescriptorHeap[CountIndex];
	uint scratch;
	bool fadeHidden = false;
	RWByteAddressBuffer frustumStamps = ResourceDescriptorHeap[FrustumIndex];
	// Under a fade root, use FadeStateCS's previous OnVisible verdict, as the engine's cull decides whether to recurse.
	const uint fadeRoot = a_inputs.Load(a_inputOffset + 48);
	bool serviced = false;
	// Without a state binding there is no verdict, so the distance test below decides.
	if (min(~fadeRoot, min(FadeRootsIndex, FadeStatesIndex)) != 0) {
		serviced = RootDecides(fadeRoot, fadeHidden);
		if (serviced) {
			if (a_count) {
				count.InterlockedAdd(kCountFadeTested, 1, scratch);
				if (fadeHidden)
					count.InterlockedAdd(kCountFadeHidden, 1, scratch);
			}
		}
	}
	// OnVisible snaps the fade of a root not in view last frame to 0 past its fade-out distance, so the draw is dropped.
	// Last frame is the last render that stamped, not stamp - 1: repeat renders and the game half share the step counter.
	const float4 fade = float4(ObjectRow(a_objectIndex, kObjectFadeNodeRow).xyz, asfloat(a_inputs.Load(a_inputOffset + 60)));
	if (!serviced && (a_flags & kObjectFadeTest) != 0 && fade.w != 0.0 && FadeEye.w != 0.0) {
		const uint previous = frustumStamps.Load(a_objectIndex * 4);
		const bool wasInView = (previous & kFrustumStampMask) == PreviousVisibilityStamp;
		const bool wasHidden = wasInView && (previous & kFrustumFadeHidden) != 0;
		// AE 105506 scales the distance by the camera's LOD factor for a positive fade distance, or by a constant for a negative one.
		const float distance = length(fade.xyz - FadeEye.xyz) * (fade.w > 0.0 ? FadeEye.w : 1.0);
		fadeHidden = distance > abs(fade.w) && (!wasInView || wasHidden);
		if (a_count) {
			count.InterlockedAdd(kCountFadeTested, 1, scratch);
			if (fadeHidden)
				count.InterlockedAdd(kCountFadeHidden, 1, scratch);
		}
	}
	frustumStamps.Store(a_objectIndex * 4, VisibilityStamp | (fadeHidden ? kFrustumFadeHidden : 0));
	return fadeHidden;
}

// Counts whether phase 1's member stamp rejected an input for want of this frame's result, or by the result.
void CountMemberRejection(uint objectIndex, bool a_rooted)
{
	RWByteAddressBuffer count = ResourceDescriptorHeap[CountIndex];
	uint scratch;
	bool stale = MemberResultsIndex == 0;
	if (!stale) {
		StructuredBuffer<uint2> results = ResourceDescriptorHeap[MemberResultsIndex];
		stale = results[objectIndex].x != VisibilityStamp;
	}
	count.InterlockedAdd(stale ? (a_rooted ? kCountMemberStaleRooted : kCountMemberStale) : kCountMemberRejected, 1, scratch);
}

// The main camera's cull before the HZB. The frustum, then the portals and occluders its root is culled through.
bool MainFrustumRejected(uint objectIndex)
{
	if (MemberResultsIndex == 0)
		return true;
	StructuredBuffer<uint2> results = ResourceDescriptorHeap[MemberResultsIndex];
	const uint2 result = results[objectIndex];
	return result.x != VisibilityStamp || asint(result.y) != 1;
}

// Decal, forward and refraction inputs still need the main camera's cull for kAccumulated, so phase 1 stamps their frustum verdict only.
// Mirrors Draws::kViewDecal + Draws::kViewForward + Draws::kViewRefraction + Draws::kViewWater
static const uint kStampOnlyViews = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 12);

// Every slot is cleared before the draw inputs write theirs. Inputs of one object would write the same query.
[numthreads(64, 1, 1)] void ClearPortalQueries(uint3 id : SV_DispatchThreadID) {
	LoadLatch();
	RWStructuredBuffer<PortalQuery> queries = ResourceDescriptorHeap[MemberQueriesIndex];
	uint capacity, stride;
	queries.GetDimensions(capacity, stride);
	const uint objectIndex = LinearThread(id.xy, 64);
	if (objectIndex >= capacity)
		return;
	PortalQuery query = (PortalQuery)0;
	query.Flags = kPortalQueryJudged;
	query.Destination = objectIndex;
	query.Generation = VisibilityStamp;
	queries[objectIndex] = query;
}

	[numthreads(64, 1, 1)] void PreparePortalQueries(uint3 id : SV_DispatchThreadID)
{
	LoadLatch();
	const uint draw = id.x;
	if (draw >= DrawCount)
		return;
	ByteAddressBuffer inputs = ResourceDescriptorHeap[InputsBuffer];
	const uint inputOffset = draw * kInputStride;
	// No view bits keeps every input. One unsigned compare: an `&&` of inequalities around an exit miscompiles on AMD RDNA2.
	if ((inputs.Load(inputOffset + 16) & (ViewBits | kStampOnlyViews)) < min(ViewBits, 1u))
		return;
	const uint objectIndex = inputs.Load(inputOffset + 32);
	RWStructuredBuffer<PortalQuery> queries = ResourceDescriptorHeap[MemberQueriesIndex];
	uint capacity, stride;
	queries.GetDimensions(capacity, stride);
	if (objectIndex >= capacity)
		return;  // ObjectFits prevents admission beyond the published batch.
	PortalQuery query = (PortalQuery)0;
	query.Bound = ObjectRow(objectIndex, kObjectBoundRow);
	query.Flags = kPortalQueryJudged;
	query.Destination = objectIndex;
	query.Generation = VisibilityStamp;
	query.Program = Culled(query.Bound.xyz, query.Bound.w) ? 0u : 1u;
	// The frame's published programs, 0 for frustum only.
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint programsIndex = latch.Load(LatchOffset + kLatchPortalPrograms);
	if (query.Program != 0 && programsIndex != 0 && RootProgramsIndex != 0) {
		const uint root = inputs.Load(inputOffset + 48);
		if (root != 0xFFFFFFFFu) {
			StructuredBuffer<uint> rootPrograms = ResourceDescriptorHeap[RootProgramsIndex];
			ByteAddressBuffer programs = ResourceDescriptorHeap[programsIndex];
			const uint program = rootPrograms[root];
			if (program < programs.Load(kPortalSetBytes)) {
				query.Program = program;
				query.Flags = 0;
				query.Bound.w = PortalRadiusWithMargin(query.Bound.w, CullMargin);
			}
		}
	}
	queries[objectIndex] = query;
}

// Puts phase 1's OccludedRetest inputs on phase 2's list, a wave at a time, growing phase 2's dispatch by whole groups of 64.
void AppendRetest(uint a_input, RWByteAddressBuffer a_count)
{
	const uint entries = WaveActiveCountBits(true);
	uint base = 0;
	if (WaveIsFirstLane()) {
		a_count.InterlockedAdd(kCountRetests, entries, base);
		const uint groups = (base + entries + 63) / 64 - (base + 63) / 64;
		if (groups != 0) {
			RWByteAddressBuffer dispatch = ResourceDescriptorHeap[RetestDispatchIndex];
			uint previous;
			dispatch.InterlockedAdd(0, groups, previous);
		}
	}
	base = WaveReadLaneFirst(base);
	RWByteAddressBuffer retests = ResourceDescriptorHeap[RetestsIndex];
	retests.Store((base + WavePrefixCountBits(true)) * 4, a_input);
}

// A DrawInput's 64 bytes loaded at once.
struct DrawInputWords
{
	uint4 words[4];
};

DrawInputWords LoadInputWords(ByteAddressBuffer a_inputs, uint a_draw)
{
	DrawInputWords loaded;
	[unroll] for (uint i = 0; i < 4; ++i)
		loaded.words[i] = a_inputs.Load4(a_draw * kInputStride + i * 16);
	return loaded;
}

// The checks that drop an input in this view before its culling. False drops it. a_objectWord gains the sun miss and local shadow bits.
bool InputKept(DrawInputWords a_words, uint a_keyWord, uint a_drawKey, uint a_phase, inout uint a_objectWord)
{
	const uint4 input = a_words.words[0];
	// A focus view casts only its target's members. One unsigned compare: an `&&` of inequalities around an exit miscompiles on
	// AMD RDNA2.
	if (min(FocusRoot, a_words.words[3].x ^ (FocusRoot - 1u)) != 0u)
		return false;
	// A focus-only caster, a hidden actor part, is the focus views' alone.
	if (FocusRoot == 0 && (input.w & kObjectFocusOnly) == kObjectFocusOnly)
		return false;
	// An object of the world while the world map hides it.
	if (((input.w >> kObjectMapHiddenShift) & MapHides()) != 0)
		return false;
	const uint objectIndex = a_words.words[2].x;
	// A row its ticket hides (LightingConstants.h's kHiddenBoundRadius): every view leaves it out.
	if (ObjectRow(objectIndex, kObjectBoundRow).w < 0.0)
		return false;
	if (a_drawKey == 0xFFFFFFFFu)
		return false;  // no key in the view's family
	// kObjectSunMiss when a sun-test pass meets no cascade. Counted for every such input to compare with the CPU.
	if ((SunState & kSunTestOn) != 0 && (input.w & kObjectSunTest) != 0) {
		uint sunScratch;
		RWByteAddressBuffer sunCount = ResourceDescriptorHeap[CountIndex];
		sunCount.InterlockedAdd(kCountSunTested, 1, sunScratch);
		const float4 sunBound = ObjectRow(objectIndex, kObjectBoundRow);
		if (!InSunCascades(sunBound.xyz, sunBound.w + CullMargin)) {
			a_objectWord |= kObjectSunMiss;
			sunCount.InterlockedAdd(kCountSunMissed, 1, sunScratch);
		}
	}
	if (LocalShadowOffset != 0) {
		const float4 bound = ObjectRow(objectIndex, kObjectBoundRow);
		a_objectWord |= (LocalShadowMask(bound.xyz, bound.w + CullMargin, (input.w & kObjectLandscapeLights) != 0, objectIndex) & 0xFu) << kObjectLocalShadowShift;
	}
	RWByteAddressBuffer count = ResourceDescriptorHeap[CountIndex];
	uint scratch;
	if (NoCasters())
		return false;
	// A sun view the frame has drop casters by feature bits, such as Interior Sun's window panes while their entries are drawn.
	if ((a_words.words[3].z & ViewExcludedFeatureBits) != 0)  // DrawInput::sunCasterExclusion
		return false;
	if (a_phase == kPhaseSingle)
		count.InterlockedAdd(kCountCasters, 1, scratch);
	// The sun entry rule.
	if (SunEntry() && OutsideSunEntry(ObjectRow(objectIndex, kObjectSunEntryRow))) {
		count.InterlockedAdd(kCountSunEntryOut, 1, scratch);
		return false;
	}
	if (MinRadius() && ObjectRow(objectIndex, kObjectBoundRow).w <= 32.0) {
		count.InterlockedAdd(kCountMinRadius, 1, scratch);
		return false;
	}
	// A sun view's contribution test. The CPU folds the projection scale into MinCasterRadius.
	if (MinTexels() && ObjectRow(objectIndex, kObjectBoundRow).w < MinCasterRadius) {
		count.InterlockedAdd(kCountBelowTexels, 1, scratch);
		return false;
	}
	// The engine casts no fading caster, so skip one under a fading or faded-out root.
	if (a_phase == kPhaseSingle && FadeRootsIndex != 0 &&
		(FadeOnVisible() ? FadedOutOfOcclusion(a_words.words[3].x) : RootFading(a_words.words[3].x))) {
		count.InterlockedAdd(kCountRootFading, 1, scratch);
		return false;
	}
	return true;
}

// One input's culling and draws for the loaded view.
void BuildInput(uint draw, DrawInputWords a_words)
{
	ByteAddressBuffer inputs = ResourceDescriptorHeap[InputsBuffer];
	ByteAddressBuffer geometries = ResourceDescriptorHeap[GeometriesBuffer];
	RWByteAddressBuffer sequences = ResourceDescriptorHeap[SequencesIndex];
	RWByteAddressBuffer count = ResourceDescriptorHeap[CountIndex];
	RWByteAddressBuffer visibility = ResourceDescriptorHeap[VisibilityIndex];

	const uint inputOffset = draw * kInputStride;
	const uint4 input = a_words.words[0];  // pipeline index, record index, geometry index, flags
	const uint objectIndex = a_words.words[2].x;
	// A shadow view's key and rows words are its family's key and the shadow row.
	const uint keyWord = KeyWord();
	const uint drawKey = keyWord != 0 ? a_words.words[1][keyWord] : input.x;
	const uint rowsWord = keyWord != 0 ? a_words.words[3].y : input.y;
	// The drawable bit is the main family's. A shadow view draws every input its bits select.
	const bool drawable = keyWord != 0 || (input.w & kInputDrawable) != 0;
	uint scratch;
	const uint phase = CullPhase();
	uint objectWord = objectIndex;
	if (!InputKept(a_words, keyWord, drawKey, phase, objectWord))
		return;
	const uint decalGroup = keyWord == 0 && (input.w & kObjectDecal) ? (input.w >> kObjectDecalGroupShift) & 3 : 0;

	// Tally for the CPU's terrain near check.
	if (phase == kPhaseOne && TerrainNear.w > 0.0 && TerrainGroup(input.w) == 1) {
		count.InterlockedAdd(kCountTerrainNearTested, 1, scratch);
		if (TerrainNearOf(ObjectRow(objectIndex, kObjectBoundRow)))
			count.InterlockedAdd(kCountTerrainNear, 1, scratch);
	}

	if (decalGroup != 0) {
		// The depth segment never submits one. A bit test, not an `&&` of inequalities (AMD RDNA2 miscompiles that around an exit).
		if (((1u << phase) & ((1u << kPhaseColour) | (1u << kPhaseSingle))) == 0u)
			return;
		const uint decalOrdinal = a_words.words[2].y;
		if (decalOrdinal >= DecalStride)
			return;  // never, the range holds every ordinal of the group
		bool culled = !drawable;
		if (drawable && CullMode() != 0) {
			count.InterlockedAdd(kCountDecalsTested, 1, scratch);
			const float4 bound = ObjectRow(objectIndex, kObjectBoundRow);
			// OnVisible stops at a faded-out root, so its decals go with it.
			bool fadeHidden = false;
			RootDecides(a_words.words[3].x, fadeHidden);
			culled = fadeHidden || DecalFadedOut(objectIndex) || Culled(bound.xyz, bound.w) || (CullMode() >= 2 && Occluded(bound.xyz, bound.w));
			if (culled)
				count.InterlockedAdd(kCountDecalsCulled, 1, scratch);
		}
		uint decalBucket = 0, decalCountWord = 0;
		uint2 decalBucketRange = uint2(0, 0);
		if (drawable) {
			if (!PlainBucketOf(kDecalSection, input.x, decalBucket, decalBucketRange, decalCountWord))
				count.InterlockedAdd(kCountUnplanned, 1, scratch);
		}
		const uint4 rows = RowsOf(input.y);
		const uint decalStreamIndex = a_words.words[2].w;
		// An ordinal per range of a chain, from the decal's own, and one for any other.
		const uint decalRanges = a_words.words[2].z;
		const uint decalLinks = (decalRanges & kRangeChain) != 0 ? (decalRanges & kRangeChainCount) : 1u;
		uint decalGeometry = input.z;
		// A drawn range is appended to its bucket's staging half, keyed by its ordinal.
		[loop] for (uint k = 0; k < decalLinks && decalGeometry != kNoNextRange; ++k)
		{
			if (decalOrdinal + k >= DecalStride)
				break;  // never, the range holds every ordinal of the group
			const uint geometryOffset = decalGeometry * kGeometryStride;
			const uint4 vertexBuffer = geometries.Load4(geometryOffset);
			const uint4 indexBuffer = geometries.Load4(geometryOffset + 16);
			const uint firstIndex = geometries.Load(geometryOffset + 32);
			const uint4 decalStream = decalStreamIndex != kNoStream ? geometries.Load4(decalStreamIndex * kGeometryStride) : vertexBuffer;
			const uint indexCount = culled ? 0 : indexBuffer.w;
			if (indexCount != 0 && decalBucketRange.y != 0) {
				RWByteAddressBuffer plainCounts = ResourceDescriptorHeap[PlainCountsIndex];
				uint taken;
				plainCounts.InterlockedAdd(decalCountWord * 4, 1, taken);
				if (taken >= decalBucketRange.y) {
					count.InterlockedAdd(kCountBucketOverflow, 1, scratch);
				} else {
					const uint staged = decalBucketRange.x + taken;
					ByteAddressBuffer decalFirsts = ResourceDescriptorHeap[PoolFirstsIndex];
					StoreShadowSequence(sequences, staged, 0, rows, objectWord, vertexBuffer, decalStream, indexBuffer, indexCount, firstIndex,
						decalFirsts.Load(decalGeometry * 4));
					// Sort key "depth" minus the ordinal, so lower ordinals draw first.
					sequences.Store(staged * kSequenceStride + kSequenceInstanceCount, 0);
					sequences.Store(staged * kSequenceStride + kSequenceVertexOffset, 0);
					sequences.Store(staged * kSequenceStride + kSequenceFirstInstance, asuint(-float(decalOrdinal + k)));
				}
			}
			decalGeometry = geometries.Load(geometryOffset + 36);  // GeometryDraw::nextRange
		}
		// A decal is never drawn in depth, and drawn in colour unless culled.
		if (phase == kPhaseColour)
			visibility.Store(objectIndex * 4, (VisibilityStamp << kVisibilityStampShift) | (culled ? kVisibilityRejectedFinal : (kVisibilityVisible | kVisibilityColourDrawn)));
		return;
	}

	// The CPU pipeline draws the forward family.
	if (keyWord == 0 && (input.w & kObjectForward) != 0)
		return;

	// A deferred range input is culled once, in the colour segment, and drawn by a later epoch from its ranges.
	if (keyWord == 0 && (a_words.words[1].x & kViewWater) != 0) {
		if (phase != kPhaseColour)
			return;  // the depth segment never submits one
		uint deferredVerdict = drawable ? kVisibilityVisible : kDeferredUndrawable;
		if (drawable && CullMode() != 0) {
			count.InterlockedAdd(kCountDeferredTested, 1, scratch);
			const float4 bound = ObjectRow(objectIndex, kObjectBoundRow);
			if (Culled(bound.xyz, bound.w)) {
				deferredVerdict = kDeferredFrustum;
			} else {
				count.InterlockedAdd(kCountDeferredInView, 1, scratch);
				if (CullMode() >= 2 && Occluded(bound.xyz, bound.w)) {
					deferredVerdict = kDeferredOccluded;
					count.InterlockedAdd(kCountDeferredOccluded, 1, scratch);
				}
			}
		}
		const bool deferredCulled = deferredVerdict != kVisibilityVisible;
		visibility.Store(objectIndex * 4, (VisibilityStamp << kVisibilityStampShift) | deferredVerdict | (deferredCulled ? 0u : kVisibilityColourDrawn));
		if (!deferredCulled)
			AppendDeferred(input.x, RowsOf(rowsWord), objectWord, input.z, a_words.words[2].z, a_words.words[2].w);
		return;
	}

	// Reading the published decision keeps depth and colour drawing the same set. Under EQUAL, colour without depth is invisible and
	// depth without colour is a hole.
	const uint published = visibility.Load(objectIndex * 4);
	const bool publishedThisFrame = (published >> kVisibilityStampShift) == VisibilityStamp;
	const uint verdict = publishedThisFrame ? (published & kVisibilityVerdictMask) : kVisibilityVisible;
	if (phase == kPhaseTwo && !(publishedThisFrame && verdict == kVisibilityOccludedRetest))
		return;
	if (phase == kPhaseColour && verdict != kVisibilityVisible)
		return;

	bool cullRejected = false, frustumRejected = false, occlusionRejected = false;
	if (phase != kPhaseColour && CullMode() != 0) {
		// Tells "the culling rejected nothing" from "the culling did not run".
		count.InterlockedAdd(kCountTested, 1, scratch);
		const float4 bound = ObjectRow(objectIndex, kObjectBoundRow);  // world centre, radius
		frustumRejected = phase == kPhaseOne ? MainFrustumRejected(objectIndex) :
		                                       (phase != kPhaseTwo && (Parabolic() ? ParabolicRejected(bound.xyz, bound.w) : (Culled(bound.xyz, bound.w) || ReachRejected(bound.xyz, bound.w))));
		// A portal-strict point light's view, gated by the caster's rooms and room frusta.
		if (!frustumRejected && phase == kPhaseSingle && StrictContext != 0)
			frustumRejected = StrictGateRejects(StrictGatesIndex, LightContextsIndex, ObjectGatesIndex, StrictContext - 1, objectIndex, bound.xyz, bound.w + CullMargin);
		if (frustumRejected) {
			count.InterlockedAdd(kCountCulled, 1, scratch);
			if (phase == kPhaseOne)
				CountMemberRejection(objectIndex, inputs.Load(inputOffset + 48) != 0xFFFFFFFFu);
		} else if (CullMode() >= 2 && Occluded(bound.xyz, bound.w)) {
			occlusionRejected = true;
			count.InterlockedAdd(kCountOccluded, 1, scratch);
		}
		cullRejected = frustumRejected || occlusionRejected;
	}
	// The feedback is frustum only, since occlusion does not stop the engine's OnVisible.
	bool fadeHidden = false;
	if (FrustumIndex != 0 && phase == kPhaseOne && !frustumRejected)
		fadeHidden = StampFrustum(inputs, inputOffset, input.w, objectIndex, true);
	// BSTreeNode::OnVisible draws nothing of a tree whose root is above the height limit.
	if (phase == kPhaseOne && !frustumRejected && (input.w & kObjectHeightTest) != 0) {
		const float3 root = ObjectRow(objectIndex, kObjectFadeNodeRow).xyz;
		fadeHidden = fadeHidden || root.z - TreeHeight.x > TreeHeight.y;
	}
	// Final, like the frustum's. Phase 2 never revisits it.
	cullRejected = cullRejected || fadeHidden;

	const bool draws = !cullRejected && drawable;

	// Phase 1 writes every candidate, so nothing stale reaches the colour segment.
	if (phase == kPhaseOne || phase == kPhaseTwo) {
		const uint decided = (frustumRejected || fadeHidden) ? kVisibilityRejectedFinal :
		                                                       (occlusionRejected ? (phase == kPhaseOne ? kVisibilityOccludedRetest : kVisibilityRejectedFinal) : kVisibilityVisible);
		visibility.Store(objectIndex * 4, (VisibilityStamp << kVisibilityStampShift) | decided | (draws ? kVisibilityDepthDrawn : 0));
		if (phase == kPhaseTwo && !occlusionRejected)
			count.InterlockedAdd(kCountRescuedByPhaseTwo, 1, scratch);
		if (phase == kPhaseOne && decided == kVisibilityOccludedRetest && RetestsIndex != 0)
			AppendRetest(draw, count);
	}
	if (phase == kPhaseColour && draws) {
		if (publishedThisFrame)
			visibility.InterlockedOr(objectIndex * 4, kVisibilityColourDrawn, scratch);
		else
			visibility.Store(objectIndex * 4, (VisibilityStamp << kVisibilityStampShift) | kVisibilityColourDrawn | kVisibilityUnpublished);
	}

	if (cullRejected)
		return;
	// Cull-only inputs have nothing to draw.
	if (!drawable)
		return;
	const uint pipeline = DrawPipeline(drawKey);  // for a shadow view, the draw's bucket
	// A shadow view's bucket is its pipeline map entry. With a slot map, the pipeline slot's entry. kNoPipeline means none.
	uint bucketKey = pipeline;
	if (BucketMapOffset != 0) {
		ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
		bucketKey = latch.Load(BucketMapOffset + (rowsWord >> 16) * 4);
	}
	if (min(pipeline ^ kNoPipeline, bucketKey ^ kNoPipeline) == 0u)
		return;
	const bool foliageBucket = min(min(BucketMapOffset, FoliageRecordsIndex), bucketKey & kBucketFoliage) != 0;
	bucketKey &= ~kBucketFoliage;
	// Terrain group 1. Near blocks go to the twin, drawn into Terrain Blending's depth and the main depth, far blocks to the main depth only.
	if ((bucketKey & kBucketTerrainPair) != 0) {
		bucketKey &= ~kBucketTerrainPair;
		if (TerrainNear.w > 0.0 && TerrainNearOf(ObjectRow(objectIndex, kObjectBoundRow)))
			bucketKey += 1;
	}
	// Colour terrain groups append to buckets of their own.
	const uint terrainGroup = phase == kPhaseColour && keyWord == 0 ? TerrainGroup(input.w) : 0;
	uint2 bucket = uint2(0, 0);
	if (BucketTableOffset != 0) {
		ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
		bucket = latch.Load2(BucketTableOffset + bucketKey * 8);
	}

	uint4 rows = RowsOf(rowsWord);
	// A shadow sequence carries its key slot's vertex layout and caster technique, so one bucket draws casters of every layout.
	uint slotTechnique = 0;
	if (SlotLayoutsOffset != 0) {
		ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
		const uint4 entry = latch.Load4(SlotLayoutsOffset + drawKey * 16);
		rows.xy = entry.xy;
		slotTechnique = entry.z;
	}

	// One draw per range. All share one visibility word.
	const uint ranges = a_words.words[2].z;
	const bool chain = (ranges & kRangeChain) != 0;
	const bool lodSkin = (ranges & kRangeLod) != 0;
	bool lodCopy = false;
	uint lodLevel = 3;
	if (lodSkin)
		lodLevel = LodLevel(a_words.words[3].x, keyWord == 0, lodCopy);
	// A face shape's positions are the whole shape's, so the second stream is the same for every range.
	const uint streamIndex = a_words.words[2].w;
	const uint4 stream = streamIndex != kNoStream ? geometries.Load4(streamIndex * kGeometryStride) : uint4(0, 0, 0, 0);
	uint nextGeometry = input.z;
	// A chain walks the geometries' nextRange links. 1024 is far past any object's LOD chain: a stale or cyclic chain then
	// draws wrong for a frame instead of walking 16383 links per input, long enough to lose the device.
	const uint links = chain ? min(ranges & kRangeChainCount, 1024u) : (lodCopy ? 2u : 1u);
	// This input's rows in its shadow family. Dropped before any bucket slot is taken, so a bucket has no hole.
	uint casterFirst = 0, casterSpan = 0;
	if (CasterRowsIndex != 0) {
		// Its draws are bucketed.
		if (BucketTableOffset == 0)
			return;
		ByteAddressBuffer casterFirsts = ResourceDescriptorHeap[CasterFirstsIndex];
		casterFirst = casterFirsts.Load(objectIndex * 4);
		if (casterFirst == 0xFFFFFFFFu) {
			count.InterlockedAdd(kCountCasterRowsLost, 1, scratch);
			return;
		}
		casterSpan = CasterSpan(ranges);
		const uint4 keys = a_words.words[1];
		casterFirst += casterSpan * ((keyWord >= 2 && keys.y != 0xFFFFFFFFu ? 1u : 0u) + (keyWord == 3 && keys.z != 0xFFFFFFFFu ? 1u : 0u));
	}
	// Taken in the depth phases, and found again by the colour segment.
	uint foliageFirst = kFoliageNumbers;
	if (foliageBucket)
		foliageFirst = ReserveFoliage(count, geometries, objectIndex, links, input.z, chain);
	[loop] for (uint link = 0; link < links && nextGeometry != kNoNextRange; ++link)
	{
		const uint geometryIndex = nextGeometry;
		const uint geometryOffset = geometryIndex * kGeometryStride;
		if (chain)
			nextGeometry = geometries.Load(geometryOffset + 36);          // GeometryDraw::nextRange
		const uint4 indexBuffer = geometries.Load4(geometryOffset + 16);  // address lo, hi, size, index count
		uint indexCount = indexBuffer.w;
		uint firstIndex = geometries.Load(geometryOffset + 32);
		if (lodSkin) {
			// Link 0 draws the level, link 1 the cross-fade copy.
			const uint4 ends = uint4(0u, geometries.Load2(geometryOffset + 40), indexCount);
			const uint begin = link == 0 ? 0u : ends[lodLevel];
			indexCount = ends[min(lodLevel + link, 3u)] - begin;
			firstIndex += begin;
		}
		if (indexCount != 0) {
			const uint drawWord = lodSkin && link != 0 ? (objectWord | kObjectCrossfadeCopy) : objectWord;
			const uint4 vertexBuffer = geometries.Load4(geometryOffset);  // address lo, hi, size, stride

			// Each range holds every draw it can receive. The guards keep each inside its range regardless.
			const uint4 secondStream = streamIndex != kNoStream ? stream : vertexBuffer;
			uint slot;
			if (BucketTableOffset != 0) {
				// Bucketed draws take the bucket's next slot. The slot is the instance the pulled vertex stage finds the sequence by.
				if (CasterRowsIndex != 0 && link >= casterSpan) {
					count.InterlockedAdd(kCountCasterRowsLost, 1, scratch);
					continue;
				}
				RWByteAddressBuffer bucketCounts = ResourceDescriptorHeap[BucketCountsIndex];
				bucketCounts.InterlockedAdd(BucketCountsBase + bucketKey * 4, 1, slot);
				if (slot < bucket.y) {
					uint drawn;
					count.InterlockedAdd(phase == kPhaseTwo ? kCountDrawnPhaseTwo : kCountDrawn, 1, drawn);
					ByteAddressBuffer poolFirsts = ResourceDescriptorHeap[PoolFirstsIndex];
					if (CasterRowsIndex != 0) {
						const uint casterRow = casterFirst + link;
						RWByteAddressBuffer casterRows = ResourceDescriptorHeap[CasterRowsIndex];
						StoreCasterRow(casterRows, casterRow, slotTechnique, rows, drawWord, vertexBuffer, secondStream);
						StoreShadowDraw(sequences, bucket.x + slot, casterRow, indexCount, firstIndex, poolFirsts.Load(geometryIndex * 4));
					} else {
						StoreShadowSequence(sequences, bucket.x + slot, slot, rows, drawWord, vertexBuffer, secondStream, indexBuffer, indexCount,
							firstIndex, poolFirsts.Load(geometryIndex * 4));
						// A foliage draw's word is its number plus one, 0 for one drawn as before.
						sequences.Store((bucket.x + slot) * kSequenceStride, foliageFirst < kFoliageNumbers ? foliageFirst + link + 1 : slotTechnique);
					}
				}
			} else if (terrainGroup != 0) {
				// Its terrain group's buckets.
				count.InterlockedAdd(kCountTerrainGroup1 + (terrainGroup - 1) * 4, 1, scratch);
				uint bucket, countWord;
				uint2 range;
				if (!PlainBucketOf(kTerrainSection, drawKey, bucket, range, countWord)) {
					count.InterlockedAdd(kCountUnplanned, 1, scratch);
					return;
				}
				RWByteAddressBuffer plainCounts = ResourceDescriptorHeap[PlainCountsIndex];
				uint taken;
				plainCounts.InterlockedAdd(countWord * 4, 1, taken);
				if (taken >= range.y) {
					count.InterlockedAdd(kCountBucketOverflow, 1, scratch);
					return;
				}
				ByteAddressBuffer terrainFirsts = ResourceDescriptorHeap[PoolFirstsIndex];
				StoreShadowSequence(sequences, range.x + taken, taken, rows, drawWord, vertexBuffer, secondStream, indexBuffer, indexCount, firstIndex,
					terrainFirsts.Load(geometryIndex * 4));
			} else {
				// The main range's buckets.
				uint bucket, countWord;
				uint2 range;
				if (!PlainBucketOf(kMainSection, drawKey, bucket, range, countWord)) {
					count.InterlockedAdd(kCountUnplanned, 1, scratch);
					return;
				}
				const bool foliage = min(FoliageRecordsIndex, range.y & kPlainBucketFoliage) != 0;
				range.y &= ~kPlainBucketFoliage;
				if (foliage) {
					const uint number = FoliageNumber(count, objectIndex, link);
					if (number < kFoliageNumbers) {
						// Lit from its IDs, by this record. Its words from kFoliageRecordObject on are the depth phases'.
						RWByteAddressBuffer records = ResourceDescriptorHeap[FoliageRecordsIndex];
						StoreCasterRow(records, number, 0, rows, drawWord, vertexBuffer, secondStream);
						records.Store(number * kFoliageRecordStride + kFoliageRecordBucket, bucket + 1);
						// The check compares the lighting with the raster draw's.
#if !defined(DCLF_FOLIAGE_CHECK)
						count.InterlockedAdd(kCountDrawn, 1, scratch);
						continue;
#endif
					}
				}
				RWByteAddressBuffer plainCounts = ResourceDescriptorHeap[PlainCountsIndex];
				uint taken;
				plainCounts.InterlockedAdd(countWord * 4, 1, taken);
				if (taken >= range.y) {
					count.InterlockedAdd(kCountBucketOverflow, 1, scratch);
					return;
				}
				count.InterlockedAdd(kCountDrawn, 1, scratch);
				ByteAddressBuffer mainFirsts = ResourceDescriptorHeap[PoolFirstsIndex];
				StoreShadowSequence(sequences, range.x + taken, taken, rows, drawWord, vertexBuffer, secondStream, indexBuffer, indexCount, firstIndex,
					mainFirsts.Load(geometryIndex * 4));
			}
		}
	}
}

[numthreads(64, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	LoadLatch();
	FoliageRecordsIndex = MainFoliageRecordsIndex;
	FoliageNumbersIndex = MainFoliageNumbersIndex;
	uint draw = dispatchID.x;
	// Phase 2 runs over phase 1's retest list, one entry per input left OccludedRetest.
	if (CullPhase() == kPhaseTwo && RetestsIndex != 0) {
		RWByteAddressBuffer retestCount = ResourceDescriptorHeap[CountIndex];
		if (draw >= retestCount.Load(kCountRetests))
			return;
		ByteAddressBuffer retests = ResourceDescriptorHeap[RetestsIndex];
		draw = retests.Load(draw * 4);
	}
	if (draw >= DrawCount)
		return;

	ByteAddressBuffer inputs = ResourceDescriptorHeap[InputsBuffer];
	const uint inputOffset = draw * kInputStride;
	// Test view types against the input's view mask before reading anything else.
	const uint viewMask = inputs.Load(inputOffset + 16);
	// No view bits keeps every input. One unsigned compare: an `&&` of inequalities around an exit miscompiles on AMD RDNA2.
	if ((viewMask & ViewBits) < min(ViewBits, 1u)) {
		if (FrustumIndex != 0 && CullPhase() == kPhaseOne && (viewMask & kStampOnlyViews) != 0) {
			const uint stampObject = inputs.Load(inputOffset + 32);
			if (CullMode() == 0 || !MainFrustumRejected(stampObject))
				StampFrustum(inputs, inputOffset, inputs.Load(inputOffset + 12), stampObject, false);
		}
		return;
	}
	BuildInput(draw, LoadInputWords(inputs, draw));
}

	// A view set's faces in one scan: a thread per input reads it once and tests it against each face's latch in turn, appending to that
	// face's buckets. The faces' latches follow each other from PushLatchOffset, and their bucket counts are face-major in one buffer.
	// Face 0's latch holds the dispatch for every face; a face not drawn has a DrawCount of 0.
	[numthreads(64, 1, 1)] void ViewFaces(uint3 dispatchID : SV_DispatchThreadID)
{
	LoadLatch();
	const uint draw = dispatchID.x;
	ByteAddressBuffer inputs = ResourceDescriptorHeap[InputsBuffer];
	DrawInputWords words = (DrawInputWords)0;
	uint viewMask = 0;
	bool loaded = false;
	[loop] for (uint face = 0; face < FaceCount; ++face)
	{
		if (face != 0) {
			LatchOffset = PushLatchOffset + face * kLatchBytes;
			LoadViewLatch();
		}
		BucketCountsBase = face * FaceBucketStride * 4;
		if (draw >= DrawCount)
			continue;
		if (!loaded) {
			viewMask = inputs.Load(draw * kInputStride + 16);
			words = LoadInputWords(inputs, draw);
			loaded = true;
		}
		// No view bits keeps every input. One unsigned compare, as in the main entry.
		if ((viewMask & ViewBits) < min(ViewBits, 1u))
			continue;
		BuildInput(draw, words);
	}
}

// A row of the views' table, a view's latch offset and outputs for one dispatch per view.
struct ShadowBuildView
{
	uint LatchAt;       // bytes into the frame slot's region
	uint DrawArgs;      // RWByteAddressBuffer: the slot's draws' arguments (StoreShadowDraw)
	uint Counts;        // RWByteAddressBuffer: the slot's counter words
	uint BucketCounts;  // RWByteAddressBuffer: the slot's bucket counts
	uint CasterRows;    // RWByteAddressBuffer: the rows every view shares (StoreCasterRow)
	uint CasterFirsts;  // ByteAddressBuffer: each object's first row (ShadowCasterRows)
};

void LoadShadowView(ShadowBuildView a_view)
{
	SequencesIndex = a_view.DrawArgs;
	CountIndex = a_view.Counts;
	LatchOffset = PushLatchOffset + a_view.LatchAt;
	BucketCountsIndex = a_view.BucketCounts;
	BucketCountsBase = 0;
	CasterRowsIndex = a_view.CasterRows;
	CasterFirstsIndex = a_view.CasterFirsts;
	LoadViewLatch();
}

// All shadow epoch views in one dispatch, a thread per input and view. y is the views' table row, so a group shares its view.
// A view's sequences take slots in its atomics' order, as in main. A y past the rows does nothing.
[numthreads(64, 1, 1)] void ShadowViews(uint3 dispatchID : SV_DispatchThreadID) {
	if (dispatchID.y >= ShadowViewRows)
		return;
	StructuredBuffer<ShadowBuildView> views = ResourceDescriptorHeap[ShadowViewsIndex];
	LoadShadowView(views[dispatchID.y]);
	const uint draw = dispatchID.x;
	// A zero latch has no inputs.
	if (draw >= DrawCount)
		return;
	ByteAddressBuffer inputs = ResourceDescriptorHeap[InputsBuffer];
	// A shadow view stamps nothing, since it is single phase.
	// No view bits keeps every input. One unsigned compare, as in the main entry.
	if ((inputs.Load(draw * kInputStride + 16) & ViewBits) < min(ViewBits, 1u))
		return;
	BuildInput(draw, LoadInputWords(inputs, draw));
}

	// Hands out the frame's caster rows before the shadow epoch's culling. Each caster gets consecutive rows, one per draw per
	// view family it has a key in. An object past the rows gets none and its views count it.
	[numthreads(64, 1, 1)] void ShadowCasterRows(uint3 dispatchID : SV_DispatchThreadID)
{
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint2 list = latch.Load2(PushLatchOffset);
	if (dispatchID.x >= list.y)
		return;
	ByteAddressBuffer inputs = ResourceDescriptorHeap[list.x];
	const uint inputOffset = dispatchID.x * kInputStride;
	const uint3 keys = inputs.Load3(inputOffset + 20);
	const uint families = (keys.x != 0xFFFFFFFFu ? 1u : 0u) + (keys.y != 0xFFFFFFFFu ? 1u : 0u) + (keys.z != 0xFFFFFFFFu ? 1u : 0u);
	if (families == 0)
		return;
	const uint rows = families * CasterSpan(inputs.Load(inputOffset + 40));
	RWByteAddressBuffer used = ResourceDescriptorHeap[PushCountIndex];
	uint first;
	used.InterlockedAdd(0, rows, first);
	RWByteAddressBuffer firsts = ResourceDescriptorHeap[PushSequencesIndex];
	firsts.Store(inputs.Load(inputOffset + 32) * 4, first + rows <= CasterRowCapacity ? first : 0xFFFFFFFFu);
}
