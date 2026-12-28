#ifndef SCENERENDERER_FADEROWS_HLSLI
#define SCENERENDERER_FADEROWS_HLSLI

// The fade roots' rows. Must match Records.h.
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

static const uint kFadeFlagFadedIn = 1u << 14;  // Mirrors kFadeFlagFadedIn
static const uint kFadeFlagSettled = 1u << 15;  // Mirrors kFadeFlagSettled
static const uint kFadeRootSeedOdd = 1u << 23;  // Mirrors kFadeRootSeedOdd

// A root's state until FadeStateCS first updates its generation is its seed, while the seed row's generation is the root's, else the
// root row's Initial. The seed carries what the engine's first OnVisible does before the node's first draw (FadeState::FirstUpdate):
// a node long unseen goes to 1 or 0 by its fade value, and a tree or plant takes one step.

// Where a root's seed is: each slot has two rows, for a generation and the next (Records.h, FadeSeedRow).
uint FadeSeedRow(uint a_root, uint a_bits) { return 2u * a_root + ((a_bits & kFadeRootSeedOdd) != 0u ? 1u : 0u); }

// Whether a root row's fade is one that no fade update has reached. The row is the mirror's, and the node's first update decides its
// fade from the distance, so it reads as faded out.
bool FadeUnreached(float a_fade, uint a_flags) { return a_fade >= 1.0 && (a_flags & (kFadeFlagFadedIn | kFadeFlagSettled)) == 0; }

#endif
