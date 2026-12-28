// Drawcall Limit Fix. What the shaders that write the ray scene's instances share (RayInstancesCS, RayGrassCS, RayTreeLodCS).

#ifndef DCLF_RAY_INSTANCE_HLSLI
#define DCLF_RAY_INSTANCE_HLSLI

// The APIs' instance layout.
struct Instance
{
	float4 Transform[3];
	uint IdAndMask;
	uint ContributionAndFlags;
	uint2 Structure;
};

static const uint kInstanceCullDisable = 1u << 0;
static const uint kInstanceFrontCounterClockwise = 1u << 1;
static const uint kInstanceForceNonOpaque = 1u << 3;

// Must match FrameRow in RayStructures.h, in words.
static const uint kActiveInstancesWord = 5;   // Mirrors offsetof(FrameRow, activeInstances) / 4
static const uint kMissingInstancesWord = 6;  // Mirrors offsetof(FrameRow, missingInstances) / 4
static const uint kWaitingInstancesWord = 7;  // Mirrors offsetof(FrameRow, waitingInstances) / 4
static const uint kMovingInstancesWord = 10;  // Mirrors offsetof(FrameRow, movingInstances) / 4
static const uint kTreeLodWord = 13;          // Mirrors offsetof(FrameRow, treeLods) / 4
static const uint kSurfacesActiveWord = 16;   // Mirrors offsetof(FrameRow, surfacesActive) / 4
static const uint kSurfacesMissingWord = 24;  // Mirrors offsetof(FrameRow, surfacesMissing) / 4

// Must match MeshSetRow in RayMeshSet.h.
struct MeshSetRow
{
	uint2 Structure;
	uint Layout;
	uint Padding;
};

#endif
