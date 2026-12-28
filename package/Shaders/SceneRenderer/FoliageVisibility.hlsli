#ifndef __SCENE_RENDERER_FOLIAGE_VISIBILITY_DEPENDENCY_HLSL__
#define __SCENE_RENDERER_FOLIAGE_VISIBILITY_DEPENDENCY_HLSL__

// Drawcall Limit Fix's foliage visibility path: the main view's trees are drawn as IDs in the Z-prepass, and compute passes light the
// pixels from them. The layouts its shaders share. Must match SceneRenderer/Render/Resources/FoliageLayout.h.

// A pixel's ID. x: this bit, the draw's number and the triangle's first vertex; y: its second vertex, then its third. Grass writes the
// same target and never sets the bit.
static const uint kFoliageIdBit = 0x80000000u;
static const uint kFoliageNumbers = 32768;  // Mirrors FoliageLayout::kNumbers. Fifteen bits
uint FoliageIdWord(uint a_number, uint a_vertex) { return kFoliageIdBit | (a_number << 16) | (a_vertex & 0xFFFFu); }
uint FoliageNumberOf(uint a_id) { return (a_id >> 16) & (kFoliageNumbers - 1); }

// A draw's record is a DrawSequence, so that the stages read it as any plain draw's. The words of its draw arguments hold these instead.
static const uint kFoliageRecordStride = 136;    // Mirrors sizeof(DrawSequence)
static const uint kFoliageRecordObject = 116;    // Mirrors offsetof(DrawSequence, indexCount). The object's index, by which the colour segment knows the record as this frame's
static const uint kFoliageRecordPose = 120;      // Mirrors offsetof(DrawSequence, instanceCount). The first group of its posed vertices
static const uint kFoliageRecordVertices = 124;  // Mirrors offsetof(DrawSequence, firstIndex). The vertices of its buffer
static const uint kFoliageRecordPoser = 128;     // Mirrors offsetof(DrawSequence, vertexOffset). The number of the draw that poses them. An object's draws of one buffer share them
static const uint kFoliageRecordBucket = 132;    // Mirrors offsetof(DrawSequence, firstInstance). Its main bucket plus one, 0 until the colour segment has filled the record in
static const uint kFoliageNoObject = 0xFFFFFFFFu;

// Posed vertices, in groups of 64.
static const uint kFoliagePoseGroup = 64;      // Mirrors FoliageLayout::kPoseGroupVertices
static const uint kFoliagePoseGroups = 32768;  // Mirrors FoliageLayout::kPoseGroups
static const uint kFoliagePosedStride = 48;    // Mirrors FoliageLayout::kPosedBytes. World position, previous one, three axes, texture coordinates, colour
// An object with more draws than this draws as before.
static const uint kFoliageMaxLinks = 16;

// The lists' tables, in bytes.
static const uint kFoliageBuckets = 4096;        // Mirrors FoliageLayout::kBuckets
static const uint kFoliageBucketStride = 48;     // Mirrors FoliageLayout::kBucketBytes
static const uint kFoliageBucketPoseArgs = 0;    // Mirrors FoliageLayout::kBucketPoseArgs. The poses' dispatch, then the first group's index and the groups' count
static const uint kFoliageBucketLightArgs = 20;  // Mirrors FoliageLayout::kBucketLightArgs. The lighting's, the same way
static const uint kFoliageBucketPoseCursor = 40;
static const uint kFoliageBucketLightCursor = 44;
static const uint kFoliageDispatchFirst = 12;
static const uint kFoliageDispatchCount = 16;
static const uint kFoliageTotals = kFoliageBuckets * kFoliageBucketStride;  // pixels, pose groups, light groups
static const uint kFoliageHash = kFoliageTotals + 16;                       // Mirrors FoliageLayout::kHashBytes. A draw's number plus one a slot
static const uint kFoliageHashSlots = 65536;
static const uint kFoliageLists = kFoliageHash + kFoliageHashSlots * 4;  // Mirrors FoliageLayout::kLists
static const uint kFoliageListStride = 24;
static const uint kFoliageListOf = 0;       // a draw's list: the number of the first draw found with its rows and bucket
static const uint kFoliageListSeen = 4;     // whether a pixel shows a vertex buffer this draw poses
static const uint kFoliageListPixels = 8;   // a list's
static const uint kFoliageListFirst = 12;   // its first pixel in the pixel list
static const uint kFoliageListGroup = 16;   // its first lighting group
static const uint kFoliageListCursor = 20;  // the pixels placed so far
// A word per pose group: the draw's number, then its group's index from bit 16.
static const uint kFoliagePoses = kFoliageLists + kFoliageNumbers * kFoliageListStride;  // Mirrors FoliageLayout::kPoses
// Two words per lighting group: its first pixel in the pixel list, then its list with its pixels' count from bit 16.
static const uint kFoliageLights = kFoliagePoses + kFoliagePoseGroups * 4;  // Mirrors FoliageLayout::kLights

// Words of the draw count buffer (BuildDrawsCS).
static const uint kCountFoliageNumbers = 212;     // Mirrors kCountFoliageNumbersWord * 4: numbers asked for
static const uint kCountFoliagePoseGroups = 216;  // Mirrors kCountFoliagePoseGroupsWord * 4: pose groups asked for
static const uint kCountFoliageRaster = 220;      // Mirrors kCountFoliageRasterWord * 4: objects drawn as before for want of room
static const uint kCountFoliagePixels = 224;      // Mirrors kCountFoliagePixelsWord * 4: pixels listed
static const uint kCountFoliageBadIds = 228;      // Mirrors kCountFoliageBadIdsWord * 4: IDs that name no draw or vertex. Must stay 0
static const uint kCountFoliageUnlit = 232;       // Mirrors kCountFoliageUnlitWord * 4: IDs of draws the colour segment drew as before or not at all
static const uint kCountFoliageChecked = 236;     // Mirrors kCountFoliageCheckedWord * 4: the ID check's pixels
static const uint kCountFoliageOutside = 240;     // Mirrors kCountFoliageOutsideWord * 4: of those, outside their triangle
static const uint kCountFoliageMissed = 244;      // Mirrors kCountFoliageMissedWord * 4: of those the depth test left out, as hidden, which the raster draw lit the same. A hole
static const uint kCountFoliageHidden = 248;      // Mirrors kCountFoliageHiddenWord * 4: of those, which the depth test left out
// Of the others, by main target: the pixels whose value is not the raster draw's, the differences' sum in 1/1024, and the largest's bits.
static const uint kCountFoliageDiffers = 252;     // Mirrors kCountFoliageDiffersWord * 4
static const uint kCountFoliageDifference = 284;  // Mirrors kCountFoliageDifferenceWord * 4
static const uint kCountFoliageLargest = 316;     // Mirrors kCountFoliageLargestWord * 4
static const uint kCountFoliageBadId = 348;       // Mirrors kCountFoliageBadIdWord * 4: one of the IDs that name nothing: its words, the draws numbered, its draw's vertices

#endif  // __SCENE_RENDERER_FOLIAGE_VISIBILITY_DEPENDENCY_HLSL__
