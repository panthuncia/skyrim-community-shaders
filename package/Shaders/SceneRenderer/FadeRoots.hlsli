#ifndef SCENERENDERER_FADEROOTS_HLSLI
#define SCENERENDERER_FADEROOTS_HLSLI

// The fade roots' rows and the frame they are stepped in. Must match Records.h. Common/DCLFObjects.hlsli has the first two under its own names.
struct FadeNodeState
{
	uint Flags;
	float CurrentFade;
	float SnapRadius;
	int LastVisible;
	float AmountFade;
	float Metric;
	float PreviousMetric;
	float Blend;
	uint Levels;
	uint Generation;
	uint Verdict;
	uint Frame;
};

struct FadeRootStatic
{
	FadeNodeState Initial;
	float Radius;
	float FadeAmount;
	float NearDistance;
	float FarDistance;
	uint Object;
	uint Bits;
	float LodScale;
	uint Generation;
};

struct FadeFrame
{
	float3 Eye;
	float LodAdjust;
	int Counter;
	float DeltaTime;
	uint FadesOn;
	uint LodUpdates;
	float FadeInTime;
	float FadeOutTime;
	float FadeInAbove;
	float FadeOutBelow;
	float BlendTime;
	float DistanceMult;
	float StepMax;
	float AmountTime;
	float MetricScale;
	float DefaultScale;
	float MetricOverride;
	uint Overridden;
	float LodFar;
	float LodNear;
	float TreeLodFar;
	float TreeLodNear;
	float LodMinimum;
	float One;
	float AmountSnapAbove;
	float AmountSnapOffset;
	float SnapRadiusLimit;
	float TreeHeightBase;
	float TreeHeightLimit;
	uint Updates;  // the game updates this render stands for, 1 at least
	float4 Divisors[4];
	// Per-frame values. The pass is prepared before the commit that writes this row.
	uint RootCount;
	uint SceneFrame;
	uint OutSlot;     // the published states this render writes
	uint CarryIndex;  // StructuredBuffer<FadeNodeState>, the states last published while States is a version not stepped yet, or 0
	// The animation job's update inputs.
	float3 AnimEye;
	float AnimLodAdjust;
	int AnimCounter;
	float AnimDeltaTime;
	float AnimStepMax;
	uint AnimPadding;
};

static const uint kFadeFlagFadedIn = 1u << 14;
static const uint kFadeFlagSettled = 1u << 15;
static const uint kFadeFlagLodInUpdate = 1u << 27;
static const uint kFadeVerdictInView = 1u << 0;
static const uint kFadeVerdictAboveLimit = 1u << 1;
static const uint kFadeVerdictServiced = 1u << 2;
static const uint kFadeVerdictDrawn = 1u << 3;
static const uint kFadeVerdictAnimated = 1u << 4;

#endif
