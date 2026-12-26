#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Model/Records.h"

namespace DCLF
{
	/**
	 * @brief A CPU port of the engine's fade OnVisible for BSFadeNode, BSLeafAnimNode and BSTreeNode (AE 1.6.1170).
	 * It follows the engine instruction for instruction, including MINSS/MAXSS and unordered comparisons,
	 * so the port, FadeStateCS.hlsl and the engine agree to the bit.
	 *
	 * The one value not computed here is the LOD step's distance scale, which uses logf and powf.
	 * The static row carries it from the CPU's CRT as FadeRootStatic::lodScale.
	 */
	namespace FadeState
	{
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
		 * @brief Render side. The fade update's inputs for this render: the engine's values from the frame ticket
		 * (TicketPart::Fades) with the main camera's eye. The step scales with the game updates the adopted snapshot stands for.
		 */
		FadeFrame SampleFrame();

		/**
		 * @brief Game half (DCLF's frame start, the ticket's parts): the fade update's engine inputs, the main camera's position, LOD
		 * factor and frustum, and the tree height test. Measured from the main camera, so they do not depend on the engine's list
		 * processes running.
		 */
		std::shared_ptr<const void> TakeTicketPart();
		/** @brief Render side. Main camera position and LOD factor (NiCamera +0x184) from the ticket. Zero when no camera was seen. */
		std::array<float, 4> FadeEye();
		/** @brief Render side. Tree height test base and limit from the ticket. The limit is +infinity when off. */
		std::array<float, 2> TreeHeightTest();
		/** @brief Render thread, at the depth commit. */
		void LatchGlobals(float (&a_eye)[4], float (&a_treeHeight)[2]);

		/** @brief Game half, while no cull runs: the engine's fade inputs now, with the main camera's eye and LOD factor. */
		FadeFrame FrameNow();
		/**
		 * @brief What the engine's next OnVisible does to a node's fade and faded-in flag: a jump to the target for one last visible
		 * more than a frame ago, one step for a leaf or tree node, whose LOD step stamps the frame first. The engine updates before it
		 * draws, so a seed carries the result and a listing's first render draws the fade the engine would. Sets the verdict too: whether
		 * OnVisible drew the node. a_state may be a_root's.
		 */
		void FirstUpdate(FadeNodeState& a_state, const FadeRootStatic& a_root, const float a_centre[3], const FadeFrame& a_frame);

		/**
		 * @brief Any thread of the game half. The LOD metric the engine's cull would leave on a_node (+0x144), from the main camera at the
		 * last frame start. The one on it now before the first.
		 */
		float MetricNow(const RE::NiAVObject& a_node);

		FadeNodeState ReadNode(const RE::NiAVObject& a_node);
		/** @brief The plan, chosen by which OnVisible the node's vtable points at. */
		std::uint32_t PlanOf(const RE::NiAVObject& a_node);
		/** @brief The node's row. Generation and object are left 0. */
		FadeRootStatic StaticOf(const RE::NiAVObject& a_node);
	}
}
