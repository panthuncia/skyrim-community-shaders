#pragma once

// A CPU port of the engine's fade OnVisible for BSFadeNode, BSLeafAnimNode and BSTreeNode (AE 1.6.1170). It follows the engine
// instruction for instruction, including MINSS/MAXSS and unordered comparisons. Any thread: it reads only its arguments.
//
// The state advances where the culling runs, since a root's fade depends on whether this frame's cull found it in view. So the
// CPU pipeline runs this port and the GPU pipeline runs FadeUpdate.hlsli. Keep the two the same: the unit test
// (tests/DrawcallLimitFixCPU/FadeUpdateTests.cpp) builds the shader's text as C++ and compares them to the bit.
//
// The one value not computed here is the LOD step's distance scale, which uses logf and powf. The static row carries it from the
// CPU's CRT as FadeRootStatic::lodScale.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Model/Records.h"

#include <cstdint>

namespace DCLF::FadeState
{
	/** @brief MINSS a, b: a when a < b, else b (b when either is NaN). */
	inline float MinSS(float a_a, float a_b) { return a_a < a_b ? a_a : a_b; }
	/** @brief MAXSS a, b: a when a > b, else b. */
	inline float MaxSS(float a_a, float a_b) { return a_a > a_b ? a_a : a_b; }
	/** @brief UCOMISS's ZF: equal, or unordered. */
	inline bool UnorderedEqual(float a_a, float a_b) { return !(a_a < a_b) && !(a_a > a_b); }

	/** @brief Update for a frame where the root's bound is in view. Returns kFadeVerdict* bits. */
	std::uint32_t OnVisible(FadeNodeState& a_state, const FadeRootStatic& a_root, const float a_centre[3], const FadeFrame& a_frame);
	/** @brief The animation job's fade update, repeated a_updates times. */
	void AnimatedUpdate(FadeNodeState& a_state, const FadeRootStatic& a_root, const float a_centre[3], const FadeFrame& a_frame, std::uint32_t a_updates);

	/**
	 * @brief Whether the next update could change whether the root is fully faded in, or with a_lod its LOD level, when the camera
	 * and the root come up to a_reach closer or farther. After this render's update. An update that a script or the animation job
	 * makes on a settled root is not foreseen.
	 */
	bool MayChange(const FadeNodeState& a_state, const FadeRootStatic& a_root, const float a_centre[3], const FadeFrame& a_frame, float a_reach, bool a_lod);

	/**
	 * @brief What the engine's next OnVisible does to a node's fade and faded-in flag: a jump to the target for one last visible
	 * more than a frame ago, one step for a leaf or tree node, whose LOD step stamps the frame first. The engine updates before it
	 * draws, so a seed carries the result and a listing's first render draws the fade the engine would. Sets the verdict too: whether
	 * OnVisible drew the node. a_state may be a_root's.
	 */
	void FirstUpdate(FadeNodeState& a_state, const FadeRootStatic& a_root, const float a_centre[3], const FadeFrame& a_frame);
}
