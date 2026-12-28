#ifndef DCLF_BUILD_DRAWS_LATCH_HLSLI
#define DCLF_BUILD_DRAWS_LATCH_HLSLI

// Byte offsets into BuildDrawsLatch (GpuLayouts.h), which says what each field holds.
// The first three words are the dispatch's groups. BuildDrawsCS reads drawCount and the three words after it at once.
static const uint kLatchDrawCount = 12;                 // Mirrors offsetof(BuildDrawsLatch, drawCount)
static const uint kLatchCullFlags = 16;                 // Mirrors offsetof(BuildDrawsLatch, cullFlags)
static const uint kLatchVisibilityStamp = 20;           // Mirrors offsetof(BuildDrawsLatch, visibilityStamp)
static const uint kLatchHzbUvScale = 24;                // Mirrors offsetof(BuildDrawsLatch, hzbUvScalePacked)
static const uint kLatchCullPlaneMask = 28;             // Mirrors offsetof(BuildDrawsLatch, cullPlaneMask)
static const uint kLatchViewProj = 32;                  // Mirrors offsetof(BuildDrawsLatch, viewProj)
static const uint kLatchCullPlanes = 96;                // Mirrors offsetof(BuildDrawsLatch, cullPlanes)
static const uint kLatchPipelineMap = 192;              // Mirrors offsetof(BuildDrawsLatch, pipelineMapOffset)
static const uint kLatchSunState = 196;                 // Mirrors offsetof(BuildDrawsLatch, sunState)
static const uint kLatchTreeHeight = 200;               // Mirrors offsetof(BuildDrawsLatch, treeHeight)
static const uint kLatchFadeEye = 208;                  // Mirrors offsetof(BuildDrawsLatch, fadeEye)
static const uint kLatchSunRegions = 224;               // Mirrors offsetof(BuildDrawsLatch, sunCascadeOffset), then sunEntryOffset and localShadowOffset
static const uint kLatchBucketTable = 236;              // Mirrors offsetof(BuildDrawsLatch, bucketTableOffset)
static const uint kLatchFadeStates = 240;               // Mirrors offsetof(BuildDrawsLatch, fadeStatesIndex)
static const uint kLatchPhaseTwoBucketTable = 244;      // Mirrors offsetof(BuildDrawsLatch, phaseTwoBucketTableOffset)
static const uint kLatchBucketMap = 248;                // Mirrors offsetof(BuildDrawsLatch, bucketMapOffset)
static const uint kLatchPlacements = 252;               // Mirrors offsetof(BuildDrawsLatch, placementsIndex)
static const uint kLatchPayload = 256;                  // Mirrors offsetof(BuildDrawsLatch, inputsIndex), then geometriesIndex, viewBits and focusRoot
static const uint kLatchRows = 272;                     // Mirrors offsetof(BuildDrawsLatch, materialRowsLo), then its high word and the pipeline rows'
static const uint kLatchFadeSeeds = 288;                // Mirrors offsetof(BuildDrawsLatch, fadeSeedsIndex)
static const uint kLatchPlainMap = 296;                 // Mirrors offsetof(BuildDrawsLatch, plainMapOffset)
static const uint kLatchTerrainNear = 304;              // Mirrors offsetof(BuildDrawsLatch, terrainNear)
static const uint kLatchPortalPrograms = 320;           // Mirrors offsetof(BuildDrawsLatch, portalProgramsIndex)
static const uint kLatchStrictLights = 324;             // Mirrors offsetof(BuildDrawsLatch, lightContextsIndex), then strictGatesIndex and strictContext
static const uint kLatchSlotLayouts = 336;              // Mirrors offsetof(BuildDrawsLatch, slotLayoutsOffset)
static const uint kLatchMinCasterRadius = 340;          // Mirrors offsetof(BuildDrawsLatch, minCasterRadius)
static const uint kLatchFadeRootBounds = 344;           // Mirrors offsetof(BuildDrawsLatch, fadeRootBoundsIndex)
static const uint kLatchAnimatedRows = 348;             // Mirrors offsetof(BuildDrawsLatch, animatedRowsLo), then its high word
static const uint kLatchFrameRows = 356;                // Mirrors offsetof(BuildDrawsLatch, frameRowsRef), two words, then frameRowsCount
static const uint kLatchCullEye = 368;                  // Mirrors offsetof(BuildDrawsLatch, cullEye)
static const uint kLatchMaterialRowsRef = 384;          // Mirrors offsetof(BuildDrawsLatch, materialRowsRef)
static const uint kLatchPreviousVisibilityStamp = 400;  // Mirrors offsetof(BuildDrawsLatch, previousVisibilityStamp)
static const uint kLatchAnimatedRowsCount = 404;        // Mirrors offsetof(BuildDrawsLatch, animatedRowsCount)
static const uint kLatchMinPixels = 408;                // Mirrors offsetof(BuildDrawsLatch, minPixels), then pixelScale
static const uint kLatchPyramidCamera = 416;            // Mirrors offsetof(BuildDrawsLatch, pyramidCameraOffset), then viewExcludedFeatureBits
static const uint kLatchBytes = 432;                    // Mirrors sizeof(BuildDrawsLatch)

// The latch's cullFlags, named as in GpuLayouts.h. The mode is in bits 0-3, the phase in bits 4-7 and the view's key word from kCullKeyShift.
static const uint kCullNoNearPlane = 0x200;            // Mirrors kCullNoNearPlane
static const uint kCullNoCasters = 0x800;              // Mirrors kCullNoCasters
static const uint kCullSunEntry = 0x1000;              // Mirrors kCullSunEntry
static const uint kCullMinRadius = 0x2000;             // Mirrors kCullMinRadius
static const uint kCullFadeOnVisible = 0x4000;         // Mirrors kCullFadeOnVisible
static const uint kCullMinTexels = 0x8000;             // Mirrors kCullMinTexels
static const uint kCullKeyShift = 16;                  // Mirrors kCullKeyShift
static const uint kCullParabolic = 0x80000;            // Mirrors kCullParabolic
static const uint kCullParabolicBack = 0x100000;       // Mirrors kCullParabolicBack
static const uint kCullParabolicBothSides = 0x200000;  // Mirrors kCullParabolicBothSides
static const uint kCullSphere = 0x400000;              // Mirrors kCullSphere
static const uint kCullMinProjected = 0x800000;        // Mirrors kCullMinProjected
static const uint kCullMapHidesShift = 24;
static const uint kCullMapHides = 1u << kCullMapHidesShift;  // Mirrors kCullMapHides

#endif  // DCLF_BUILD_DRAWS_LATCH_HLSLI
