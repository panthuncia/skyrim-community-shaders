#ifndef SCENERENDERER_FADEROOTS_HLSLI
#define SCENERENDERER_FADEROOTS_HLSLI

#include "SceneRenderer/FadeRows.hlsli"

// The frame the fade roots are stepped in. Must match Records.h.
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
	uint MapHides;  // 1 while the world map hides the world
};

static const uint kFadeFlagFadedIn = 1u << 14;
static const uint kFadeFlagSettled = 1u << 15;
static const uint kFadeFlagLodInUpdate = 1u << 27;
// The node's byte +0x153 (FadeNodeState::Levels bits 8-15). Must match Records.h, which says what each means.
static const uint kFadeLodTypeMask = 0xFu;
static const uint kFadeTransitionMask = 0x70u;
static const uint kFadeTransitionDownNext = 0x00u;
static const uint kFadeTransitionDown = 0x10u;
static const uint kFadeTransitionSettled = 0x20u;
static const uint kFadeTransitionUp = 0x30u;
static const uint kFadeTransitionUpNext = 0x40u;
static const uint kFadeTransitionMoved = 0x80u;
static const uint kFadeVerdictInView = 1u << 0;
static const uint kFadeVerdictAboveLimit = 1u << 1;
static const uint kFadeVerdictServiced = 1u << 2;
static const uint kFadeVerdictDrawn = 1u << 3;
static const uint kFadeVerdictAnimated = 1u << 4;

#endif
